#include "fizmo_library.hpp"
#include "window_wayland_impl.hpp"

#if defined(OS_LINUX) && defined(FIZMO_HAS_WAYLAND)

#include "Wayland/wayland_client.hpp"
#include "../../x11_compat.hpp"
#include "../../Input/keys.hpp"
#include "../../Graphics/Renderer/Impl/renderer_pixels_impl.hpp"
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <clocale>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace fizmo {
namespace windows {
namespace detail {
namespace {

using Clock = std::chrono::steady_clock;

int create_shm_file(std::size_t size) noexcept {
    int fd = -1;
#if defined(MFD_CLOEXEC)
    fd = memfd_create("fizmo-wayland-shm", MFD_CLOEXEC | MFD_ALLOW_SEALING);
#endif
    if (fd < 0) {
        char name[64];
        for (int attempt = 0; attempt < 32 && fd < 0; ++attempt) {
            std::snprintf(name, sizeof(name), "/fizmo-wl-%d-%ld-%d", static_cast<int>(getpid()), static_cast<long>(Clock::now().time_since_epoch().count() & 0xFFFFFF), attempt);
            fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
            if (fd >= 0) shm_unlink(name);
        }
    }
    if (fd < 0) return -1;
    int r = 0;
    do { r = ftruncate(fd, static_cast<off_t>(size)); } while (r < 0 && errno == EINTR);
    if (r < 0) { ::close(fd); return -1; }
    return fd;
}

struct ShmBuffer {
    wl_buffer*    buffer = nullptr;
    void*         data   = nullptr;
    std::size_t   size   = 0;
    int           width  = 0;
    int           height = 0;
    int           stride = 0;
    std::uint32_t format = 0;
    bool          busy   = false;

    ShmBuffer() = default;
    ShmBuffer(const ShmBuffer&) = delete;
    ShmBuffer& operator=(const ShmBuffer&) = delete;

    ~ShmBuffer() {
        if (buffer) wl_buffer_destroy(buffer);
        if (data && data != MAP_FAILED) munmap(data, size);
    }

    std::uint32_t* pixels() noexcept { return static_cast<std::uint32_t*>(data); }

    static void on_release(void* data, wl_buffer*) {
        static_cast<ShmBuffer*>(data)->busy = false;
    }

    static std::unique_ptr<ShmBuffer> create(wl_shm* shm, int w, int h, std::uint32_t format) {
        if (!shm || w <= 0 || h <= 0) return nullptr;
        std::unique_ptr<ShmBuffer> b(new ShmBuffer());
        b->width  = w;
        b->height = h;
        b->stride = w * 4;
        b->format = format;
        b->size   = static_cast<std::size_t>(b->stride) * static_cast<std::size_t>(h);
        const int fd = create_shm_file(b->size);
        if (fd < 0) return nullptr;
        b->data = mmap(nullptr, b->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (b->data == MAP_FAILED) { b->data = nullptr; ::close(fd); return nullptr; }
        wl_shm_pool* pool = wl_shm_create_pool(shm, fd, static_cast<std::int32_t>(b->size));
        if (!pool) { ::close(fd); return nullptr; }
        b->buffer = wl_shm_pool_create_buffer(pool, 0, w, h, b->stride, format);
        wl_shm_pool_destroy(pool);
        ::close(fd);
        if (!b->buffer) return nullptr;
        static const wl_buffer_listener listener = { &ShmBuffer::on_release };
        wl_buffer_add_listener(b->buffer, &listener, b.get());
        return b;
    }
};

class ShmPool {
private:
    std::vector<std::unique_ptr<ShmBuffer>> m_buffers;

public:
    static constexpr std::size_t kMaxBuffers = 4;

    ShmBuffer* acquire(wl_shm* shm, int w, int h, std::uint32_t format) {
        for (std::size_t i = 0; i < m_buffers.size();) {
            ShmBuffer* b = m_buffers[i].get();
            if (!b->busy && (b->width != w || b->height != h || b->format != format)) m_buffers.erase(m_buffers.begin() + static_cast<std::ptrdiff_t>(i));
            else ++i;
        }
        for (auto& b : m_buffers) if (!b->busy && b->width == w && b->height == h && b->format == format) return b.get();
        if (m_buffers.size() >= kMaxBuffers) return nullptr;
        std::unique_ptr<ShmBuffer> b = ShmBuffer::create(shm, w, h, format);
        if (!b) return nullptr;
        m_buffers.push_back(std::move(b));
        return m_buffers.back().get();
    }

    void clear() noexcept { m_buffers.clear(); }
};

struct OutputInfo {
    std::uint32_t name     = 0;
    wl_output*    output   = nullptr;
    zxdg_output_v1* xdg    = nullptr;
    int           scale    = 1;
    int           x = 0, y = 0;
    int           logical_w = 0, logical_h = 0;
    int           mode_w = 0, mode_h = 0;
    int           refresh_mhz = 0;
    int           mm_w = 0, mm_h = 0;
    bool          has_logical_pos = false;
    std::string   connector;
    std::string   description;
};

constexpr std::uint32_t kFormatARGB = 0;
constexpr std::uint32_t kFormatXRGB = 1;

std::string env_string(const char* name) {
    const char* v = std::getenv(name);
    return v ? std::string(v) : std::string();
}

int utf8_codepoints_before(const std::string& s, std::size_t byte_offset) noexcept {
    int count = 0;
    for (std::size_t i = 0; i < s.size() && i < byte_offset; ++i) if ((static_cast<unsigned char>(s[i]) & 0xC0) != 0x80) ++count;
    return count;
}

int hex_value(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::vector<std::string> parse_uri_list(const std::string& data) {
    std::vector<std::string> out;
    std::size_t start = 0;

    while (start < data.size()) {
        std::size_t end = data.find('\n', start);
        if (end == std::string::npos) end = data.size();
        std::string line = data.substr(start, end - start);
        start = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == '\0')) line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        if (line.compare(0, 7, "file://") == 0) {
            line.erase(0, 7);
            const std::size_t slash = line.find('/');
            if (slash != std::string::npos) line.erase(0, slash);
        }
        std::string path;
        for (std::size_t i = 0; i < line.size(); ++i) {
            if (line[i] == '%' && i + 2 < line.size() && hex_value(line[i + 1]) >= 0 && hex_value(line[i + 2]) >= 0) {
                path.push_back(static_cast<char>(hex_value(line[i + 1]) * 16 + hex_value(line[i + 2])));
                i += 2;
            } else path.push_back(line[i]);
        }
        if (!path.empty()) out.push_back(path);
    }

    return out;
}

bool read_pipe(int fd, std::string& out, int timeout_ms) {
    out.clear();
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
    char buf[4096];

    for (;;) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (left <= 0) return false;
        pollfd p{ fd, POLLIN, 0 };
        const int r = poll(&p, 1, static_cast<int>(left));
        if (r < 0) { if (errno == EINTR) continue; return false; }
        if (r == 0) return false;
        const ssize_t n = read(fd, buf, sizeof(buf));
        if (n < 0) { if (errno == EINTR || errno == EAGAIN) continue; return false; }
        if (n == 0) return true;
        out.append(buf, static_cast<std::size_t>(n));
        if (out.size() > (64u << 20)) return false;
    }
}

void write_all(int fd, const std::string& data) noexcept {
    std::size_t off = 0;
    while (off < data.size()) {
        const ssize_t n = write(fd, data.data() + off, data.size() - off);
        if (n < 0) { if (errno == EINTR) continue; return; }
        off += static_cast<std::size_t>(n);
    }
}

input::Modifiers xkb_modifiers(xkb_state* state) noexcept {
    input::Modifiers m = input::Modifiers::None;
    if (!state) return m;
    wayland::XkbLib& x = wayland::xkb();
    auto on = [&](const char* name) { return x.state_mod_name_is_active(state, name, XKB_STATE_MODS_EFFECTIVE) > 0; };
    if (on(XKB_MOD_NAME_SHIFT)) m |= input::Modifiers::Shift;
    if (on(XKB_MOD_NAME_CTRL))  m |= input::Modifiers::Control;
    if (on(XKB_MOD_NAME_ALT))   m |= input::Modifiers::Alt;
    if (on(XKB_MOD_NAME_LOGO))  m |= input::Modifiers::Meta;
    if (on(XKB_MOD_NAME_CAPS))  m |= input::Modifiers::CapsLock;
    if (on(XKB_MOD_NAME_NUM))   m |= input::Modifiers::NumLock;
    if (on("Mod5"))             m |= input::Modifiers::AltGr;
    return m;
}

std::string key_name_of(xkb_keysym_t ks, const std::string& text) {
    switch (ks) {
        case XKB_KEY_space:            return "Space";
        case XKB_KEY_Return:
        case XKB_KEY_KP_Enter:         return "Enter";
        case XKB_KEY_Tab:
        case XKB_KEY_ISO_Left_Tab:     return "Tab";
        case XKB_KEY_BackSpace:        return "Backspace";
        case XKB_KEY_Escape:           return "Escape";
        case XKB_KEY_Shift_L:          return "LeftShift";
        case XKB_KEY_Shift_R:          return "RightShift";
        case XKB_KEY_Control_L:        return "LeftControl";
        case XKB_KEY_Control_R:        return "RightControl";
        case XKB_KEY_Alt_L:            return "LeftAlt";
        case XKB_KEY_Alt_R:
        case XKB_KEY_ISO_Level3_Shift: return "RightAlt";
        case XKB_KEY_Left:             return "LeftArrow";
        case XKB_KEY_Right:            return "RightArrow";
        case XKB_KEY_Up:               return "UpArrow";
        case XKB_KEY_Down:             return "DownArrow";
        default: break;
    }

    if (!text.empty() && static_cast<unsigned char>(text[0]) >= 0x20 && text[0] != 0x7F) return text;
    char buf[64];
    const int n = wayland::xkb().keysym_get_name(ks, buf, sizeof(buf));
    return n > 0 ? std::string(buf) : std::string();
}

struct CursorChoice {
    std::uint32_t      shape;
    const char* const* names;
};

const CursorChoice& cursor_choice(SystemCursor c) noexcept {
    static const char* const arrow[]    = { "default", "left_ptr", "arrow", nullptr };
    static const char* const ibeam[]    = { "text", "xterm", "ibeam", nullptr };
    static const char* const hand[]     = { "pointer", "hand2", "hand1", "pointing_hand", nullptr };
    static const char* const cross[]    = { "crosshair", "cross", "tcross", nullptr };
    static const char* const wait[]     = { "wait", "watch", nullptr };
    static const char* const progress[] = { "progress", "left_ptr_watch", "watch", nullptr };
    static const char* const forbid[]   = { "not-allowed", "crossed_circle", "forbidden", nullptr };
    static const char* const move[]     = { "move", "all-scroll", "fleur", "size_all", nullptr };
    static const char* const ew[]       = { "ew-resize", "sb_h_double_arrow", "size_hor", nullptr };
    static const char* const ns[]       = { "ns-resize", "sb_v_double_arrow", "size_ver", nullptr };
    static const char* const nwse[]     = { "nwse-resize", "size_fdiag", "bottom_right_corner", nullptr };
    static const char* const nesw[]     = { "nesw-resize", "size_bdiag", "bottom_left_corner", nullptr };
    static const char* const help[]     = { "help", "question_arrow", "whats_this", nullptr };

    static const CursorChoice table[] = {
        { WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT,     arrow },
        { WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_TEXT,        ibeam },
        { WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_POINTER,     hand },
        { WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_CROSSHAIR,   cross },
        { WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_WAIT,        wait },
        { WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_PROGRESS,    progress },
        { WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NOT_ALLOWED, forbid },
        { WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_MOVE,        move },
        { WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_EW_RESIZE,   ew },
        { WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NS_RESIZE,   ns },
        { WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NWSE_RESIZE, nwse },
        { WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NESW_RESIZE, nesw },
        { WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_HELP,        help },
    };

    const std::size_t i = static_cast<std::size_t>(c);
    return i < sizeof(table) / sizeof(table[0]) ? table[i] : table[0];
}

enum class Edge : std::uint8_t { None = 0, Top, Bottom, Left, Right, TopLeft, TopRight, BottomLeft, BottomRight };

std::uint32_t edge_to_xdg(Edge e) noexcept {
    switch (e) {
        case Edge::Top:         return XDG_TOPLEVEL_RESIZE_EDGE_TOP;
        case Edge::Bottom:      return XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM;
        case Edge::Left:        return XDG_TOPLEVEL_RESIZE_EDGE_LEFT;
        case Edge::Right:       return XDG_TOPLEVEL_RESIZE_EDGE_RIGHT;
        case Edge::TopLeft:     return XDG_TOPLEVEL_RESIZE_EDGE_TOP_LEFT;
        case Edge::TopRight:    return XDG_TOPLEVEL_RESIZE_EDGE_TOP_RIGHT;
        case Edge::BottomLeft:  return XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM_LEFT;
        case Edge::BottomRight: return XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM_RIGHT;
        default:                return XDG_TOPLEVEL_RESIZE_EDGE_NONE;
    }
}

SystemCursor edge_cursor(Edge e) noexcept {
    switch (e) {
        case Edge::Top:
        case Edge::Bottom:      return SystemCursor::ResizeVertical;
        case Edge::Left:
        case Edge::Right:       return SystemCursor::ResizeHorizontal;
        case Edge::TopLeft:
        case Edge::BottomRight: return SystemCursor::ResizeDiagonalNWSE;
        case Edge::TopRight:
        case Edge::BottomLeft:  return SystemCursor::ResizeDiagonalNESW;
        default:                return SystemCursor::Arrow;
    }
}

class WaylandWindow;

struct DecorPart {
    wl_surface*    surface    = nullptr;
    wl_subsurface* subsurface = nullptr;
    wp_viewport*   viewport   = nullptr;
    ShmPool        pool;
    int            x = 0, y = 0;
    int            w = 0, h = 0;

    void destroy() noexcept {
        pool.clear();
        if (viewport) { wp_viewport_destroy(viewport); viewport = nullptr; }
        if (subsurface) { wl_subsurface_destroy(subsurface); subsurface = nullptr; }
        if (surface) { wl_surface_destroy(surface); surface = nullptr; }
    }
};

enum class DecorButton : std::uint8_t { None = 0, Minimize, Maximize, Close };

class CopyPresenter final : public linux_native::PixelPresenter {
public:
    std::uint32_t* dst    = nullptr;
    int            width  = 0;
    int            height = 0;

    bool present_pixels(const std::uint32_t* src, unsigned int w, unsigned int h, unsigned int stride) noexcept override {
        if (!dst || !src) return false;
        const int rows = std::min(height, static_cast<int>(h)), cols = std::min(width, static_cast<int>(w));
        for (int y = 0; y < rows; ++y) {
            const std::uint32_t* in = reinterpret_cast<const std::uint32_t*>(reinterpret_cast<const unsigned char*>(src) + static_cast<std::size_t>(y) * stride);
            std::uint32_t* out = dst + static_cast<std::size_t>(y) * static_cast<std::size_t>(width);
            for (int x = 0; x < cols; ++x) out[x] = in[x] | 0xFF000000u;
        }
        return true;
    }
};

class WaylandWindow final : public ImplBase, public linux_native::PixelPresenter {
private:
    static constexpr unsigned long kDoubleClickMs   = 400;
    static constexpr int           kDoubleClickSlop = 4;
    static constexpr int           kBarHeight       = 32;
    static constexpr int           kButtonWidth     = 44;
    static constexpr int           kGripSize        = 6;

    wl_display*                     m_display        = nullptr;
    wl_registry*                    m_registry       = nullptr;
    wl_compositor*                  m_compositor     = nullptr;
    std::uint32_t                   m_compositor_ver = 0;
    wl_subcompositor*               m_subcompositor  = nullptr;
    wl_shm*                         m_shm            = nullptr;
    xdg_wm_base*                    m_wm_base        = nullptr;
    wl_seat*                        m_seat           = nullptr;
    std::uint32_t                   m_seat_ver       = 0;
    wl_data_device_manager*         m_ddm            = nullptr;
    std::uint32_t                   m_ddm_ver        = 0;
    zxdg_decoration_manager_v1*     m_decoration_mgr = nullptr;
    wp_viewporter*                  m_viewporter     = nullptr;
    wp_fractional_scale_manager_v1* m_fractional_mgr = nullptr;
    wp_cursor_shape_manager_v1*     m_cursor_shape_mgr = nullptr;
    zwp_relative_pointer_manager_v1* m_relative_mgr  = nullptr;
    zwp_pointer_constraints_v1*     m_constraints    = nullptr;
    zwp_text_input_manager_v3*      m_text_input_mgr = nullptr;
    xdg_activation_v1*              m_activation     = nullptr;
    xdg_toplevel_icon_manager_v1*   m_icon_mgr       = nullptr;
    zxdg_output_manager_v1*         m_xdg_output_mgr = nullptr;
    std::vector<std::unique_ptr<OutputInfo>> m_outputs;

    wl_surface*                     m_surface        = nullptr;
    xdg_surface*                    m_xdg_surface    = nullptr;
    xdg_toplevel*                   m_toplevel       = nullptr;
    zxdg_toplevel_decoration_v1*    m_decoration     = nullptr;
    wp_viewport*                    m_viewport       = nullptr;
    wp_fractional_scale_v1*         m_fractional     = nullptr;

    wl_pointer*                     m_pointer        = nullptr;
    wl_keyboard*                    m_keyboard       = nullptr;
    wl_touch*                       m_touch          = nullptr;
    wl_data_device*                 m_data_device    = nullptr;
    wp_cursor_shape_device_v1*      m_cursor_shape   = nullptr;
    zwp_relative_pointer_v1*        m_relative       = nullptr;
    zwp_locked_pointer_v1*          m_locked_pointer = nullptr;
    zwp_text_input_v3*              m_text_input     = nullptr;
    xdg_activation_token_v1*        m_activation_token = nullptr;

    wl_surface*                     m_cursor_surface = nullptr;
    wl_cursor_theme*                m_cursor_theme   = nullptr;
    int                             m_cursor_theme_size = 0;
    ShmPool                         m_cursor_pool;
    SystemCursor                    m_cursor_kind    = SystemCursor::Arrow;
    bool                            m_custom_cursor  = false;
    std::vector<std::uint32_t>      m_custom_pixels;
    int                             m_custom_w = 0, m_custom_h = 0, m_custom_hx = 0, m_custom_hy = 0;
    SystemCursor                    m_applied_cursor = SystemCursor::Count;
    std::uint32_t                   m_pointer_serial = 0;
    wl_surface*                     m_pointer_surface = nullptr;

    xkb_context*                    m_xkb_context    = nullptr;
    xkb_keymap*                     m_xkb_keymap     = nullptr;
    xkb_state*                      m_xkb_state      = nullptr;
    xkb_compose_table*              m_compose_table  = nullptr;
    xkb_compose_state*              m_compose_state  = nullptr;
    std::int32_t                    m_repeat_rate    = 25;
    std::int32_t                    m_repeat_delay   = 600;
    std::uint32_t                   m_repeat_key     = 0;
    bool                            m_repeating      = false;
    Clock::time_point               m_repeat_next{};
    std::set<std::uint32_t>         m_keys_down;
    bool                            m_keyboard_focus = false;

    std::function<void(void*)>      m_paint_callback;
    fizmo::colors::Color            m_background;
    x11::Handle                     m_handle;
    ShmPool                         m_main_pool;

    bool                            m_open           = false;
    bool                            m_configured     = false;
    bool                            m_need_paint     = false;
    bool                            m_erase          = true;
    bool                            m_csd            = false;
    bool                            m_csd_wanted     = true;
    std::string                     m_title;
    std::string                     m_app_id;

    int                             m_logical_w      = 0;
    int                             m_logical_h      = 0;
    int                             m_pending_w      = 0;
    int                             m_pending_h      = 0;
    int                             m_last_cfg_w     = -1;
    int                             m_last_cfg_h     = -1;
    bool                            m_pending_max    = false;
    bool                            m_pending_full   = false;
    bool                            m_pending_active = false;
    bool                            m_pending_resizing = false;
    bool                            m_pending_tiled  = false;
    bool                            m_pending_suspended = false;
    bool                            m_maximized      = false;
    bool                            m_fullscreen     = false;
    bool                            m_activated      = false;
    bool                            m_tiled          = false;
    bool                            m_suspended      = false;
    bool                            m_resizable      = true;
    unsigned int                    m_min_w = 0, m_min_h = 0;
    unsigned int                    m_pixel_w        = 0;
    unsigned int                    m_pixel_h        = 0;
    WindowMode                      m_mode           = WindowMode::Windowed;

    double                          m_scale          = 1.0;
    std::uint32_t                   m_scale120       = 0;
    int                             m_preferred_int_scale = 0;
    std::vector<wl_output*>         m_entered;

    DecorPart                       m_bar;
    DecorPart                       m_edges[3];
    std::unique_ptr<graphics::detail::PixelRendererImpl> m_title_renderer;
    CopyPresenter                   m_title_copy;
    x11::Handle                     m_title_handle;
    bool                            m_title_ready    = false;
    DecorButton                     m_hover_button   = DecorButton::None;
    DecorButton                     m_pressed_button = DecorButton::None;
    double                          m_decor_x = 0.0, m_decor_y = 0.0;
    unsigned long                   m_bar_last_click = 0;

    double                          m_px = 0.0, m_py = 0.0;
    bool                            m_have_pos       = false;
    unsigned long                   m_last_click_time   = 0;
    unsigned int                    m_last_click_button = 0;
    int                             m_last_click_x = 0, m_last_click_y = 0;
    std::uint32_t                   m_last_serial    = 0;

    bool                            m_axis_pending   = false;
    double                          m_axis_x = 0.0, m_axis_y = 0.0;
    std::int32_t                    m_axis_v120_x = 0, m_axis_v120_y = 0;
    bool                            m_axis_has120    = false;
    std::int32_t                    m_axis_discrete_x = 0, m_axis_discrete_y = 0;
    bool                            m_axis_has_discrete = false;
    double                          m_wheel_acc      = 0.0;

    bool                            m_locked         = false;
    bool                            m_cursor_visible = true;
    double                          m_rel_rem_x = 0.0, m_rel_rem_y = 0.0;

    struct TouchPoint { std::int32_t id; double x; double y; };
    std::vector<TouchPoint>         m_touches;
    std::int32_t                    m_touch_primary  = -1;
    bool                            m_touch_emulate  = true;
    double                          m_ref_x = 0.0, m_ref_y = 0.0;
    bool                            m_have_ref       = false;

    std::string                     m_clipboard;
    std::string                     m_clip_marker;
    wl_data_source*                 m_source         = nullptr;
    bool                            m_own_clipboard  = false;
    std::map<wl_data_offer*, std::vector<std::string>> m_offers;
    wl_data_offer*                  m_selection_offer = nullptr;
    wl_data_offer*                  m_dnd_offer      = nullptr;
    std::uint32_t                   m_dnd_serial     = 0;
    bool                            m_dnd_accept     = false;
    bool                            m_dnd_inside     = false;
    double                          m_dnd_x = 0.0, m_dnd_y = 0.0;
    bool                            m_drop_enabled   = true;

    bool                            m_text_active    = true;
    bool                            m_ti_focused     = false;
    bool                            m_ti_enabled     = false;
    std::string                     m_ti_pending_preedit;
    int                             m_ti_pending_cursor = -1;
    bool                            m_ti_has_preedit = false;
    std::string                     m_ti_pending_commit;
    bool                            m_ti_has_commit  = false;
    std::string                     m_preedit;
    int                             m_ti_rect_x = 0, m_ti_rect_y = 0, m_ti_rect_w = 1, m_ti_rect_h = 1;

    std::vector<std::unique_ptr<ShmBuffer>> m_icon_buffers;
    std::vector<std::vector<std::uint32_t>> m_icon_pixels;
    std::vector<int>                m_icon_sizes;

    bool                            m_failed         = false;
    bool                            m_size_dirty     = false;

    static WaylandWindow* self(void* d) noexcept { return static_cast<WaylandWindow*>(d); }

    void dispatch(WindowEvent& e) noexcept { if (m_event_handler) m_event_handler->dispatch_event(e); }

    static unsigned int clamp_coord(double v) noexcept { return v <= 0.0 ? 0u : static_cast<unsigned int>(v); }

    int bar_height() const noexcept { return m_csd && !m_fullscreen ? kBarHeight : 0; }

    unsigned int to_pixels(int logical) const noexcept {
        return static_cast<unsigned int>(std::max(1L, std::lround(static_cast<double>(logical) * m_scale)));
    }

    int to_logical(unsigned int pixels) const noexcept {
        return std::max(1, static_cast<int>(std::lround(static_cast<double>(pixels) / m_scale)));
    }

public:
    WaylandWindow(IWindowEventHandler* handler, const fizmo::colors::Color& color) noexcept : ImplBase(handler), m_background(color) {
        m_handle.backend = linux_native::Backend::Wayland;
        m_handle.presenter = this;
    }

    ~WaylandWindow() noexcept override { shutdown(); }

    bool connect() noexcept {
        if (!wayland::client().ok || !wayland::xkb().ok) return false;
        m_display = wl_display_connect(nullptr);
        if (!m_display) return false;
        m_registry = wl_display_get_registry(m_display);
        static const wl_registry_listener listener = { &WaylandWindow::on_global, &WaylandWindow::on_global_remove };
        wl_registry_add_listener(m_registry, &listener, this);
        if (wl_display_roundtrip(m_display) < 0) return false;
        if (wl_display_roundtrip(m_display) < 0) return false;
        if (!m_compositor || !m_shm || !m_wm_base) return false;
        m_xkb_context = wayland::xkb().context_new(XKB_CONTEXT_NO_FLAGS);
        load_compose();
        m_handle.wayland_display = m_display;
        return true;
    }

    bool create(unsigned int width, unsigned int height, const std::string& title) noexcept override {
        if (!m_display || m_surface) return false;

        try {
            m_title = title;
            m_logical_w = static_cast<int>(std::max(1u, width));
            m_logical_h = static_cast<int>(std::max(1u, height));
            m_pixel_w = static_cast<unsigned int>(m_logical_w);
            m_pixel_h = static_cast<unsigned int>(m_logical_h);
            m_surface = wl_compositor_create_surface(m_compositor);
            if (!m_surface) return false;
            static const wl_surface_listener surface_listener = {
                &WaylandWindow::on_surface_enter, &WaylandWindow::on_surface_leave,
                &WaylandWindow::on_surface_preferred_scale, &WaylandWindow::on_surface_preferred_transform
            };
            wl_surface_add_listener(m_surface, &surface_listener, this);
            if (m_viewporter) m_viewport = wp_viewporter_get_viewport(m_viewporter, m_surface);

            if (m_fractional_mgr && m_viewport) {
                m_fractional = wp_fractional_scale_manager_v1_get_fractional_scale(m_fractional_mgr, m_surface);
                static const wp_fractional_scale_v1_listener fl = { &WaylandWindow::on_fractional_scale };
                wp_fractional_scale_v1_add_listener(m_fractional, &fl, this);
            }

            m_xdg_surface = xdg_wm_base_get_xdg_surface(m_wm_base, m_surface);
            static const xdg_surface_listener xs = { &WaylandWindow::on_xdg_surface_configure };
            xdg_surface_add_listener(m_xdg_surface, &xs, this);
            m_toplevel = xdg_surface_get_toplevel(m_xdg_surface);
            static const xdg_toplevel_listener tl = {
                &WaylandWindow::on_toplevel_configure, &WaylandWindow::on_toplevel_close,
                &WaylandWindow::on_toplevel_bounds, &WaylandWindow::on_toplevel_capabilities
            };
            xdg_toplevel_add_listener(m_toplevel, &tl, this);
            xdg_toplevel_set_title(m_toplevel, m_title.c_str());
            if (!m_app_id.empty()) xdg_toplevel_set_app_id(m_toplevel, m_app_id.c_str());
            apply_size_limits();

            if (m_decoration_mgr) {
                m_decoration = zxdg_decoration_manager_v1_get_toplevel_decoration(m_decoration_mgr, m_toplevel);
                static const zxdg_toplevel_decoration_v1_listener dl = { &WaylandWindow::on_decoration_configure };
                zxdg_toplevel_decoration_v1_add_listener(m_decoration, &dl, this);
                zxdg_toplevel_decoration_v1_set_mode(m_decoration, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
                m_csd = false;
            } else {
                m_csd = m_csd_wanted && m_subcompositor != nullptr;
            }

            update_geometry();
            apply_icons();
            wl_surface_commit(m_surface);
            m_handle.wayland_surface = m_surface;
            m_open = true;
            const auto deadline = Clock::now() + std::chrono::seconds(3);

            while (!m_configured && !m_failed && Clock::now() < deadline) {
                if (wl_display_roundtrip(m_display) < 0) { m_failed = true; break; }
            }

            if (!m_configured) { destroy_window(); m_open = false; return false; }
            activate_from_environment();
            m_need_paint = true;
            paint_now();
            wl_display_flush(m_display);
            return true;
        } catch (...) {
            destroy_window();
            m_open = false;
            return false;
        }
    }

    void poll_events() noexcept override {
        if (!m_display) return;
        pump(0);
        if (m_size_dirty && m_open) refresh_size();
        process_repeat();
        if (m_need_paint && m_configured && m_open) paint_now();
        if (m_display) wl_display_flush(m_display);
    }

    bool is_open() const noexcept override { return m_open; }

    void close() noexcept override {
        if (!m_open) return;
        m_open = false;
        destroy_window();
        if (m_display) wl_display_flush(m_display);
    }

    void set_background_color(const fizmo::colors::Color& color) noexcept override {
        m_background = color;
        invalidate();
    }

    void set_background_erase(bool enabled) noexcept override { m_erase = enabled; }

    void invalidate() noexcept override { m_need_paint = true; }

    void* native_handle() const noexcept override { return static_cast<void*>(const_cast<x11::Handle*>(&m_handle)); }

    void set_paint_callback(std::function<void(void*)> cb) noexcept override {
        m_paint_callback = std::move(cb);
        m_need_paint = true;
    }

    bool present_pixels(const std::uint32_t* xrgb, unsigned int width, unsigned int height, unsigned int stride_bytes) noexcept override {
        if (!m_surface || !m_configured || !xrgb || width == 0 || height == 0) return false;

        try {
            ShmBuffer* b = m_main_pool.acquire(m_shm, static_cast<int>(width), static_cast<int>(height), kFormatXRGB);
            if (!b) return false;
            const std::size_t row = static_cast<std::size_t>(width) * 4u;
            const unsigned char* src = reinterpret_cast<const unsigned char*>(xrgb);
            unsigned char* dst = static_cast<unsigned char*>(b->data);
            for (unsigned int y = 0; y < height; ++y) std::memcpy(dst + static_cast<std::size_t>(y) * static_cast<std::size_t>(b->stride), src + static_cast<std::size_t>(y) * stride_bytes, row);
            commit_buffer(b);
            return true;
        } catch (...) {
            return false;
        }
    }

    bool set_cursor_locked(bool locked) noexcept override {
        if (!m_surface || !m_pointer) return false;
        if (locked == m_locked) return true;

        if (locked) {
            if (!m_constraints || !m_relative) return false;
            m_locked_pointer = zwp_pointer_constraints_v1_lock_pointer(m_constraints, m_surface, m_pointer, nullptr, ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_PERSISTENT);
            if (!m_locked_pointer) return false;
            static const zwp_locked_pointer_v1_listener ll = { &WaylandWindow::on_pointer_locked, &WaylandWindow::on_pointer_unlocked };
            zwp_locked_pointer_v1_add_listener(m_locked_pointer, &ll, this);
            m_locked = true;
            m_rel_rem_x = m_rel_rem_y = 0.0;
        } else {
            release_lock();
        }

        apply_cursor();
        wl_surface_commit(m_surface);
        wl_display_flush(m_display);
        return true;
    }

    bool cursor_locked() const noexcept override { return m_locked; }

    void set_cursor_visible(bool visible) noexcept override {
        m_cursor_visible = visible;
        m_applied_cursor = SystemCursor::Count;
        apply_cursor();
        if (m_display) wl_display_flush(m_display);
    }

    bool cursor_visible() const noexcept override { return m_cursor_visible; }

    void set_title(const std::string& title) noexcept override {
        try { m_title = title; } catch (...) { return; }
        if (m_toplevel) xdg_toplevel_set_title(m_toplevel, m_title.c_str());
        if (m_csd) draw_decorations();
        if (m_display) wl_display_flush(m_display);
    }

    bool position(int& x, int& y) const noexcept override { x = y = 0; return false; }
    bool set_position(int, int) noexcept override { return false; }

    bool set_size(unsigned int w, unsigned int h) noexcept override {
        if (!m_surface || w == 0 || h == 0) return false;
        if (m_maximized || m_fullscreen) return false;
        m_logical_w = to_logical(w);
        m_logical_h = to_logical(h);
        if (!m_resizable) apply_size_limits();
        update_geometry();
        refresh_size();
        commit_state();
        return true;
    }

    void set_resizable(bool resizable) noexcept override {
        m_resizable = resizable;
        apply_size_limits();
        update_geometry();
        commit_state();
    }

    void set_min_size(unsigned int w, unsigned int h) noexcept override {
        m_min_w = w;
        m_min_h = h;
        apply_size_limits();
        commit_state();
    }

    void minimize() noexcept override {
        if (!m_toplevel) return;
        xdg_toplevel_set_minimized(m_toplevel);
        wl_display_flush(m_display);
    }

    void maximize() noexcept override {
        if (!m_toplevel) return;
        xdg_toplevel_set_maximized(m_toplevel);
        wl_display_flush(m_display);
    }

    void restore() noexcept override {
        if (!m_toplevel) return;
        xdg_toplevel_unset_maximized(m_toplevel);
        if (m_suspended) request_activation();
        wl_display_flush(m_display);
    }

    void focus() noexcept override { request_activation(); }

    bool set_mode(WindowMode mode, int monitor) noexcept override {
        if (!m_toplevel) return false;

        if (mode == WindowMode::Windowed) {
            xdg_toplevel_unset_fullscreen(m_toplevel);
        } else {
            wl_output* out = nullptr;
            if (monitor >= 0 && monitor < static_cast<int>(m_outputs.size())) out = m_outputs[static_cast<std::size_t>(monitor)]->output;
            xdg_toplevel_set_fullscreen(m_toplevel, out);
        }

        m_mode = mode;
        wl_display_flush(m_display);
        return true;
    }

    WindowMode mode() const noexcept override { return m_mode; }
    float dpi_scale() const noexcept override { return static_cast<float>(m_scale); }

    int monitor_index() const noexcept override {
        for (std::size_t i = 0; i < m_outputs.size(); ++i)
            for (wl_output* o : m_entered) if (o == m_outputs[i]->output) return static_cast<int>(i);
        return 0;
    }

    bool set_system_cursor(SystemCursor shape) noexcept override {
        if (static_cast<std::size_t>(shape) >= static_cast<std::size_t>(SystemCursor::Count)) return false;
        m_cursor_kind = shape;
        m_custom_cursor = false;
        m_applied_cursor = SystemCursor::Count;
        apply_cursor();
        if (m_display) wl_display_flush(m_display);
        return m_cursor_shape_mgr != nullptr || wayland::cursor_lib().ok;
    }

    bool set_cursor_image(const images::BitmapImage& img, int hot_x, int hot_y) noexcept override {
        if (!img.is_valid_image()) return false;

        try {
            const std::size_t n = static_cast<std::size_t>(img.width()) * img.height();
            std::vector<std::uint32_t> px(n);
            const colors::Color* src = img.pixels().data();
            for (std::size_t i = 0; i < n; ++i) {
                const unsigned int a = src[i].alpha();
                const unsigned int r = (src[i].red() * a + 127) / 255, g = (src[i].green() * a + 127) / 255, b = (src[i].blue() * a + 127) / 255;
                px[i] = (a << 24) | (r << 16) | (g << 8) | b;
            }
            m_custom_pixels = std::move(px);
        } catch (...) {
            return false;
        }

        m_custom_w  = static_cast<int>(img.width());
        m_custom_h  = static_cast<int>(img.height());
        m_custom_hx = std::max(0, std::min(hot_x, m_custom_w - 1));
        m_custom_hy = std::max(0, std::min(hot_y, m_custom_h - 1));
        m_custom_cursor = true;
        m_applied_cursor = SystemCursor::Count;
        apply_cursor();
        if (m_display) wl_display_flush(m_display);
        return true;
    }

    bool set_icons(const std::vector<const images::BitmapImage*>& images) noexcept override {
        try {
            std::vector<std::vector<std::uint32_t>> pixels;
            std::vector<int> sizes;
            for (const images::BitmapImage* img : images) {
                if (!img || !img->is_valid_image() || img->width() != img->height()) continue;
                const std::size_t n = static_cast<std::size_t>(img->width()) * img->height();
                std::vector<std::uint32_t> px(n);
                const colors::Color* src = img->pixels().data();
                for (std::size_t i = 0; i < n; ++i) {
                    const unsigned int a = src[i].alpha();
                    const unsigned int r = (src[i].red() * a + 127) / 255, g = (src[i].green() * a + 127) / 255, b = (src[i].blue() * a + 127) / 255;
                    px[i] = (a << 24) | (r << 16) | (g << 8) | b;
                }
                pixels.push_back(std::move(px));
                sizes.push_back(static_cast<int>(img->width()));
            }
            if (pixels.empty()) return false;
            m_icon_pixels = std::move(pixels);
            m_icon_sizes = std::move(sizes);
        } catch (...) {
            return false;
        }

        if (m_toplevel) {
            apply_icons();
            commit_state();
        }

        return m_icon_mgr != nullptr || !m_toplevel;
    }

    void set_app_id(const std::string& id) noexcept override {
        try { m_app_id = id; } catch (...) { return; }
        if (m_toplevel && !m_app_id.empty()) {
            xdg_toplevel_set_app_id(m_toplevel, m_app_id.c_str());
            wl_display_flush(m_display);
        }
    }

    std::string clipboard_text() noexcept override {
        if (!m_display) return {};
        if (m_own_clipboard) return m_clipboard;
        if (!m_selection_offer) return {};

        try {
            const auto it = m_offers.find(m_selection_offer);
            if (it == m_offers.end()) return {};
            static const char* const prefs[] = { "text/plain;charset=utf-8", "UTF8_STRING", "text/plain", "TEXT", "STRING" };
            const char* mime = nullptr;
            for (const char* p : prefs) {
                for (const std::string& m : it->second) if (m == p) { mime = p; break; }
                if (mime) break;
            }
            if (!mime) return {};
            std::string out;
            receive_offer(m_selection_offer, mime, out);
            return out;
        } catch (...) {
            return {};
        }
    }

    bool set_clipboard_text(const std::string& text) noexcept override {
        if (!m_display || !m_ddm || !m_data_device) return false;

        try { m_clipboard = text; } catch (...) { return false; }
        if (m_source) { wl_data_source_destroy(m_source); m_source = nullptr; }
        m_source = wl_data_device_manager_create_data_source(m_ddm);
        if (!m_source) return false;
        static const wl_data_source_listener sl = {
            &WaylandWindow::on_source_target, &WaylandWindow::on_source_send, &WaylandWindow::on_source_cancelled,
            &WaylandWindow::on_source_dnd_performed, &WaylandWindow::on_source_dnd_finished, &WaylandWindow::on_source_action
        };
        wl_data_source_add_listener(m_source, &sl, this);
        wl_data_source_offer(m_source, "text/plain;charset=utf-8");
        wl_data_source_offer(m_source, "text/plain");
        wl_data_source_offer(m_source, "UTF8_STRING");
        wl_data_source_offer(m_source, "TEXT");
        wl_data_source_offer(m_source, "STRING");
        if (m_clip_marker.empty()) {
            char marker[96];
            std::snprintf(marker, sizeof(marker), "application/x-fizmo-clipboard-%d-%p", static_cast<int>(getpid()), static_cast<void*>(this));
            try { m_clip_marker = marker; } catch (...) {}
        }
        if (!m_clip_marker.empty()) wl_data_source_offer(m_source, m_clip_marker.c_str());
        wl_data_device_set_selection(m_data_device, m_source, m_last_serial);
        m_own_clipboard = true;
        wl_display_flush(m_display);
        return true;
    }

    void set_drop_enabled(bool enabled) noexcept override { m_drop_enabled = enabled; }

    void start_text_input() noexcept override {
        m_text_active = true;
        update_text_input();
    }

    void stop_text_input() noexcept override {
        m_text_active = false;
        if (m_compose_state) wayland::xkb().compose_state_reset(m_compose_state);
        update_text_input();
        if (!m_preedit.empty()) {
            m_preedit.clear();
            WindowEvent e;
            e.type = WindowEventType::TextEditing;
            dispatch(e);
        }
    }

    bool text_input_active() const noexcept override { return m_text_active; }

    void set_text_input_rect(int x, int y, unsigned int w, unsigned int h) noexcept override {
        m_ti_rect_x = static_cast<int>(std::lround(x / m_scale));
        m_ti_rect_y = static_cast<int>(std::lround(y / m_scale));
        m_ti_rect_w = std::max(1, static_cast<int>(std::lround(w / m_scale)));
        m_ti_rect_h = std::max(1, static_cast<int>(std::lround(h / m_scale)));

        if (m_text_input && m_ti_enabled) {
            zwp_text_input_v3_set_cursor_rectangle(m_text_input, m_ti_rect_x, m_ti_rect_y, m_ti_rect_w, m_ti_rect_h);
            zwp_text_input_v3_commit(m_text_input);
            wl_display_flush(m_display);
        }
    }

    void set_touch_mouse_emulation(bool enabled) noexcept { m_touch_emulate = enabled; }

    void shutdown() noexcept {
        destroy_window();
        release_seat();
        if (m_cursor_theme) { wayland::cursor_lib().theme_destroy(m_cursor_theme); m_cursor_theme = nullptr; }
        if (m_cursor_surface) { wl_surface_destroy(m_cursor_surface); m_cursor_surface = nullptr; }
        m_cursor_pool.clear();
        for (auto& o : m_outputs) destroy_output(*o);
        m_outputs.clear();
        if (m_xdg_output_mgr) { zxdg_output_manager_v1_destroy(m_xdg_output_mgr); m_xdg_output_mgr = nullptr; }
        if (m_icon_mgr) { xdg_toplevel_icon_manager_v1_destroy(m_icon_mgr); m_icon_mgr = nullptr; }
        if (m_activation) { xdg_activation_v1_destroy(m_activation); m_activation = nullptr; }
        if (m_text_input_mgr) { zwp_text_input_manager_v3_destroy(m_text_input_mgr); m_text_input_mgr = nullptr; }
        if (m_constraints) { zwp_pointer_constraints_v1_destroy(m_constraints); m_constraints = nullptr; }
        if (m_relative_mgr) { zwp_relative_pointer_manager_v1_destroy(m_relative_mgr); m_relative_mgr = nullptr; }
        if (m_cursor_shape_mgr) { wp_cursor_shape_manager_v1_destroy(m_cursor_shape_mgr); m_cursor_shape_mgr = nullptr; }
        if (m_fractional_mgr) { wp_fractional_scale_manager_v1_destroy(m_fractional_mgr); m_fractional_mgr = nullptr; }
        if (m_viewporter) { wp_viewporter_destroy(m_viewporter); m_viewporter = nullptr; }
        if (m_decoration_mgr) { zxdg_decoration_manager_v1_destroy(m_decoration_mgr); m_decoration_mgr = nullptr; }
        if (m_ddm) { wl_data_device_manager_destroy(m_ddm); m_ddm = nullptr; }
        if (m_wm_base) { xdg_wm_base_destroy(m_wm_base); m_wm_base = nullptr; }
        if (m_shm) { wl_shm_destroy(m_shm); m_shm = nullptr; }
        if (m_subcompositor) { wl_subcompositor_destroy(m_subcompositor); m_subcompositor = nullptr; }
        if (m_compositor) { wl_compositor_destroy(m_compositor); m_compositor = nullptr; }
        if (m_registry) { wl_registry_destroy(m_registry); m_registry = nullptr; }
        wayland::XkbLib& x = wayland::xkb();
        if (m_compose_state) { x.compose_state_unref(m_compose_state); m_compose_state = nullptr; }
        if (m_compose_table) { x.compose_table_unref(m_compose_table); m_compose_table = nullptr; }
        if (m_xkb_state) { x.state_unref(m_xkb_state); m_xkb_state = nullptr; }
        if (m_xkb_keymap) { x.keymap_unref(m_xkb_keymap); m_xkb_keymap = nullptr; }
        if (m_xkb_context) { x.context_unref(m_xkb_context); m_xkb_context = nullptr; }
        if (m_display) { wl_display_flush(m_display); wl_display_disconnect(m_display); m_display = nullptr; }
        m_handle.wayland_display = nullptr;
        m_handle.wayland_surface = nullptr;
    }

private:
    void destroy_output(OutputInfo& o) noexcept {
        if (o.xdg) { zxdg_output_v1_destroy(o.xdg); o.xdg = nullptr; }
        if (o.output) {
            if (wl_output_get_version(o.output) >= 3) wl_output_release(o.output);
            else wl_output_destroy(o.output);
            o.output = nullptr;
        }
    }

    void release_lock() noexcept {
        if (m_locked_pointer) { zwp_locked_pointer_v1_destroy(m_locked_pointer); m_locked_pointer = nullptr; }
        m_locked = false;
    }

    void release_seat() noexcept {
        release_lock();
        if (m_activation_token) { xdg_activation_token_v1_destroy(m_activation_token); m_activation_token = nullptr; }
        if (m_text_input) { zwp_text_input_v3_destroy(m_text_input); m_text_input = nullptr; }
        if (m_source) { wl_data_source_destroy(m_source); m_source = nullptr; }
        for (auto& o : m_offers) wl_data_offer_destroy(o.first);
        m_offers.clear();
        m_selection_offer = nullptr;
        m_dnd_offer = nullptr;
        if (m_data_device) {
            if (m_ddm_ver >= 2) wl_data_device_release(m_data_device);
            else wl_data_device_destroy(m_data_device);
            m_data_device = nullptr;
        }
        if (m_relative) { zwp_relative_pointer_v1_destroy(m_relative); m_relative = nullptr; }
        if (m_cursor_shape) { wp_cursor_shape_device_v1_destroy(m_cursor_shape); m_cursor_shape = nullptr; }
        if (m_pointer) { if (m_seat_ver >= 3) wl_pointer_release(m_pointer); else wl_pointer_destroy(m_pointer); m_pointer = nullptr; }
        if (m_keyboard) { if (m_seat_ver >= 3) wl_keyboard_release(m_keyboard); else wl_keyboard_destroy(m_keyboard); m_keyboard = nullptr; }
        if (m_touch) { if (m_seat_ver >= 3) wl_touch_release(m_touch); else wl_touch_destroy(m_touch); m_touch = nullptr; }
        if (m_seat) { if (m_seat_ver >= 5) wl_seat_release(m_seat); else wl_seat_destroy(m_seat); m_seat = nullptr; }
    }

    void destroy_window() noexcept {
        release_lock();
        m_bar.destroy();
        for (DecorPart& p : m_edges) p.destroy();
        m_main_pool.clear();
        m_icon_buffers.clear();
        if (m_text_input && m_ti_enabled) {
            zwp_text_input_v3_disable(m_text_input);
            zwp_text_input_v3_commit(m_text_input);
            m_ti_enabled = false;
        }
        if (m_fractional) { wp_fractional_scale_v1_destroy(m_fractional); m_fractional = nullptr; }
        if (m_viewport) { wp_viewport_destroy(m_viewport); m_viewport = nullptr; }
        if (m_decoration) { zxdg_toplevel_decoration_v1_destroy(m_decoration); m_decoration = nullptr; }
        if (m_toplevel) { xdg_toplevel_destroy(m_toplevel); m_toplevel = nullptr; }
        if (m_xdg_surface) { xdg_surface_destroy(m_xdg_surface); m_xdg_surface = nullptr; }
        if (m_surface) { wl_surface_destroy(m_surface); m_surface = nullptr; }
        m_handle.wayland_surface = nullptr;
        m_pointer_surface = nullptr;
        m_entered.clear();
        m_configured = false;
    }

    void pump(int timeout_ms) noexcept {
        if (!m_display || m_failed) return;

        while (wl_display_prepare_read(m_display) != 0) {
            if (wl_display_dispatch_pending(m_display) < 0) { connection_lost(); return; }
        }

        if (wl_display_flush(m_display) < 0 && errno != EAGAIN) {
            wl_display_cancel_read(m_display);
            connection_lost();
            return;
        }

        pollfd p{ wl_display_get_fd(m_display), POLLIN, 0 };
        int r = 0;
        do { r = poll(&p, 1, timeout_ms); } while (r < 0 && errno == EINTR);

        if (r > 0 && (p.revents & POLLIN)) {
            if (wl_display_read_events(m_display) < 0) { connection_lost(); return; }
        } else {
            wl_display_cancel_read(m_display);
        }

        if (wl_display_dispatch_pending(m_display) < 0) connection_lost();
    }

    void connection_lost() noexcept {
        if (m_failed) return;
        m_failed = true;
        if (!m_open) return;
        WindowEvent e;
        e.type = WindowEventType::WindowClose;
        dispatch(e);
        m_open = false;
    }

    void commit_state() noexcept {
        if (!m_surface || !m_configured) return;
        wl_surface_commit(m_surface);
        wl_display_flush(m_display);
    }

    void commit_buffer(ShmBuffer* b) noexcept {
        b->busy = true;
        wl_surface_attach(m_surface, b->buffer, 0, 0);
        if (wl_surface_get_version(m_surface) >= 4) wl_surface_damage_buffer(m_surface, 0, 0, b->width, b->height);
        else wl_surface_damage(m_surface, 0, 0, m_logical_w, m_logical_h);
        wl_surface_commit(m_surface);
        wl_display_flush(m_display);
    }

    void paint_now() noexcept {
        if (!m_surface || !m_configured) return;
        m_need_paint = false;

        if (m_paint_callback) {
            m_paint_callback(nullptr);
        } else {
            ShmBuffer* b = nullptr;
            try { b = m_main_pool.acquire(m_shm, static_cast<int>(m_pixel_w), static_cast<int>(m_pixel_h), kFormatXRGB); } catch (...) { b = nullptr; }
            if (!b) { m_need_paint = true; return; }
            const std::uint32_t c = 0xFF000000u | (static_cast<std::uint32_t>(m_background.red()) << 16) | (static_cast<std::uint32_t>(m_background.green()) << 8) | m_background.blue();
            std::fill(b->pixels(), b->pixels() + static_cast<std::size_t>(b->width) * b->height, c);
            commit_buffer(b);
        }

        WindowEvent e;
        e.type = WindowEventType::WindowExpose;
        dispatch(e);
    }

    void apply_size_limits() noexcept {
        if (!m_toplevel) return;
        const int bar = bar_height();

        if (!m_resizable) {
            xdg_toplevel_set_min_size(m_toplevel, m_logical_w, m_logical_h + bar);
            xdg_toplevel_set_max_size(m_toplevel, m_logical_w, m_logical_h + bar);
            return;
        }

        const int mw = m_min_w ? to_logical(m_min_w) : 0;
        const int mh = m_min_h ? to_logical(m_min_h) + bar : 0;
        xdg_toplevel_set_min_size(m_toplevel, mw, mh);
        xdg_toplevel_set_max_size(m_toplevel, 0, 0);
    }

    void update_geometry() noexcept {
        if (!m_surface) return;
        if (m_viewport) wp_viewport_set_destination(m_viewport, m_logical_w, m_logical_h);
        const int bar = bar_height();

        if (m_xdg_surface) {
            if (m_csd && !m_fullscreen) xdg_surface_set_window_geometry(m_xdg_surface, 0, -bar, m_logical_w, m_logical_h + bar);
            else xdg_surface_set_window_geometry(m_xdg_surface, 0, 0, m_logical_w, m_logical_h);
        }

        layout_decorations();
    }

    void refresh_size() noexcept {
        m_size_dirty = false;
        const unsigned int pw = to_pixels(m_logical_w), ph = to_pixels(m_logical_h);
        if (pw == m_pixel_w && ph == m_pixel_h) return;
        m_pixel_w = pw;
        m_pixel_h = ph;
        m_event_handler->update_size(pw, ph);
        WindowEvent e;
        e.type = WindowEventType::WindowResize;
        e.x = pw;
        e.y = ph;
        dispatch(e);
        m_need_paint = true;
    }

    void set_scale(double s) noexcept {
        if (s <= 0.0) s = 1.0;
        if (!m_viewport) s = 1.0;
        if (std::abs(s - m_scale) < 1e-6) return;
        m_scale = s;
        WindowEvent e;
        e.type = WindowEventType::DpiChanged;
        e.dpi_scale = static_cast<float>(m_scale);
        dispatch(e);
        apply_size_limits();
        m_size_dirty = true;
        m_applied_cursor = SystemCursor::Count;
        apply_cursor();
        if (m_csd) draw_decorations();
        m_need_paint = true;
    }

    void recompute_scale() noexcept {
        if (m_scale120) { set_scale(m_scale120 / 120.0); return; }
        if (m_preferred_int_scale > 0) { set_scale(static_cast<double>(m_preferred_int_scale)); return; }
        int best = 1;
        for (wl_output* o : m_entered)
            for (auto& info : m_outputs) if (info->output == o) best = std::max(best, info->scale);
        set_scale(static_cast<double>(best));
    }

    void activate_from_environment() noexcept {
        const char* token = std::getenv("XDG_ACTIVATION_TOKEN");
        if (!token || !*token || !m_activation || !m_surface) return;
        xdg_activation_v1_activate(m_activation, token, m_surface);
        unsetenv("XDG_ACTIVATION_TOKEN");
    }

    void request_activation() noexcept {
        if (!m_activation || !m_surface) return;
        if (m_activation_token) { xdg_activation_token_v1_destroy(m_activation_token); m_activation_token = nullptr; }
        m_activation_token = xdg_activation_v1_get_activation_token(m_activation);
        if (!m_activation_token) return;
        static const xdg_activation_token_v1_listener al = { &WaylandWindow::on_activation_done };
        xdg_activation_token_v1_add_listener(m_activation_token, &al, this);
        if (m_seat && m_last_serial) xdg_activation_token_v1_set_serial(m_activation_token, m_last_serial, m_seat);
        xdg_activation_token_v1_set_surface(m_activation_token, m_surface);
        if (!m_app_id.empty()) xdg_activation_token_v1_set_app_id(m_activation_token, m_app_id.c_str());
        xdg_activation_token_v1_commit(m_activation_token);
        wl_display_flush(m_display);
    }

    void apply_icons() noexcept {
        if (!m_icon_mgr || !m_toplevel || m_icon_pixels.empty()) return;

        try {
            std::vector<std::unique_ptr<ShmBuffer>> buffers;
            xdg_toplevel_icon_v1* icon = xdg_toplevel_icon_manager_v1_create_icon(m_icon_mgr);
            if (!icon) return;

            for (std::size_t i = 0; i < m_icon_pixels.size(); ++i) {
                const int s = m_icon_sizes[i];
                std::unique_ptr<ShmBuffer> b = ShmBuffer::create(m_shm, s, s, kFormatARGB);
                if (!b) continue;
                std::memcpy(b->data, m_icon_pixels[i].data(), m_icon_pixels[i].size() * 4u);
                xdg_toplevel_icon_v1_add_buffer(icon, b->buffer, 1);
                buffers.push_back(std::move(b));
            }

            xdg_toplevel_icon_manager_v1_set_icon(m_icon_mgr, m_toplevel, icon);
            xdg_toplevel_icon_v1_destroy(icon);
            m_icon_buffers = std::move(buffers);
        } catch (...) {}
    }

    void load_compose() noexcept {
        wayland::XkbLib& x = wayland::xkb();
        if (!x.compose_ok || !m_xkb_context) return;
        std::string locale;

        try {
            locale = env_string("LC_ALL");
            if (locale.empty()) locale = env_string("LC_CTYPE");
            if (locale.empty()) locale = env_string("LANG");
            if (locale.empty()) locale = "C";
        } catch (...) {
            return;
        }

        m_compose_table = x.compose_table_new_from_locale(m_xkb_context, locale.c_str(), XKB_COMPOSE_COMPILE_NO_FLAGS);
        if (m_compose_table) m_compose_state = x.compose_state_new(m_compose_table, XKB_COMPOSE_STATE_NO_FLAGS);
    }

    bool surface_is_decor(wl_surface* s) const noexcept {
        if (!s) return false;
        if (s == m_bar.surface) return true;
        for (const DecorPart& p : m_edges) if (s == p.surface) return true;
        return false;
    }

    void ensure_part(DecorPart& p) noexcept {
        if (p.surface || !m_subcompositor || !m_surface) return;
        p.surface = wl_compositor_create_surface(m_compositor);
        if (!p.surface) return;
        p.subsurface = wl_subcompositor_get_subsurface(m_subcompositor, p.surface, m_surface);
        if (m_viewporter) p.viewport = wp_viewporter_get_viewport(m_viewporter, p.surface);
    }

    void layout_decorations() noexcept {
        const bool show = m_csd && !m_fullscreen && m_surface;

        if (!show) {
            m_bar.destroy();
            for (DecorPart& p : m_edges) p.destroy();
            return;
        }

        const int bar = kBarHeight;
        const bool grips = !m_maximized && !m_tiled && m_resizable;
        ensure_part(m_bar);
        m_bar.x = 0; m_bar.y = -bar; m_bar.w = m_logical_w; m_bar.h = bar;

        if (grips) {
            for (DecorPart& p : m_edges) ensure_part(p);
            m_edges[0].x = -kGripSize; m_edges[0].y = -bar;        m_edges[0].w = kGripSize; m_edges[0].h = m_logical_h + bar + kGripSize;
            m_edges[1].x = m_logical_w; m_edges[1].y = -bar;       m_edges[1].w = kGripSize; m_edges[1].h = m_logical_h + bar + kGripSize;
            m_edges[2].x = 0;          m_edges[2].y = m_logical_h; m_edges[2].w = m_logical_w; m_edges[2].h = kGripSize;
        } else {
            for (DecorPart& p : m_edges) p.destroy();
        }

        draw_decorations();
    }

    void present_part(DecorPart& p, const std::function<void(std::uint32_t*, int, int)>& draw) noexcept {
        if (!p.surface || p.w <= 0 || p.h <= 0) return;
        const double s = p.viewport ? m_scale : 1.0;
        const int pw = std::max(1, static_cast<int>(std::lround(p.w * s)));
        const int ph = std::max(1, static_cast<int>(std::lround(p.h * s)));
        ShmBuffer* b = nullptr;
        try { b = p.pool.acquire(m_shm, pw, ph, kFormatARGB); } catch (...) { b = nullptr; }
        if (!b) return;
        draw(b->pixels(), pw, ph);
        wl_subsurface_set_position(p.subsurface, p.x, p.y);
        if (p.viewport) wp_viewport_set_destination(p.viewport, p.w, p.h);
        b->busy = true;
        wl_surface_attach(p.surface, b->buffer, 0, 0);
        if (wl_surface_get_version(p.surface) >= 4) wl_surface_damage_buffer(p.surface, 0, 0, pw, ph);
        else wl_surface_damage(p.surface, 0, 0, p.w, p.h);
        wl_surface_commit(p.surface);
    }

    DecorButton button_at(double x, double y) const noexcept {
        if (y < 0.0 || y >= kBarHeight) return DecorButton::None;
        const int right = m_logical_w;
        if (x >= right - kButtonWidth && x < right) return DecorButton::Close;
        if (m_resizable && x >= right - 2 * kButtonWidth && x < right - kButtonWidth) return DecorButton::Maximize;
        const int min_left = right - (m_resizable ? 3 : 2) * kButtonWidth;
        if (x >= min_left && x < min_left + kButtonWidth) return DecorButton::Minimize;
        return DecorButton::None;
    }

    void draw_decorations() noexcept {
        if (!m_bar.surface) return;
        const bool active = m_activated;
        const std::uint32_t bg = active ? 0xFF2B2B2Fu : 0xFF3A3A3Eu;
        const std::uint32_t fg = active ? 0xFFE6E6E6u : 0xFF9A9A9Eu;
        const std::uint32_t hover = 0xFF4A4A50u;
        const std::uint32_t close_hover = 0xFFC42B1Cu;
        const double s = m_bar.viewport ? m_scale : 1.0;
        const int logical_w = m_bar.w;
        const bool resizable = m_resizable;
        const DecorButton hovered = m_hover_button;
        const bool maximized = m_maximized;

        present_part(m_bar, [&](std::uint32_t* px, int pw, int ph) {
            std::fill(px, px + static_cast<std::size_t>(pw) * ph, bg);
            draw_title(px, pw, ph, bg, fg, s, (resizable ? 3 : 2) * static_cast<int>(std::lround(kButtonWidth * s)));
            auto fill = [&](int x0, int y0, int x1, int y1, std::uint32_t c) {
                x0 = std::max(0, x0); y0 = std::max(0, y0); x1 = std::min(pw, x1); y1 = std::min(ph, y1);
                for (int y = y0; y < y1; ++y) std::fill(px + static_cast<std::size_t>(y) * pw + x0, px + static_cast<std::size_t>(y) * pw + std::max(x0, x1), c);
            };
            const int t = std::max(1, static_cast<int>(std::lround(s)));
            const int bw = static_cast<int>(std::lround(kButtonWidth * s));
            const int g = static_cast<int>(std::lround(10 * s));
            auto button = [&](int index, DecorButton which) {
                const int x1 = static_cast<int>(std::lround(logical_w * s)) - index * bw;
                const int x0 = x1 - bw;
                if (hovered == which) fill(x0, 0, x1, ph, which == DecorButton::Close ? close_hover : hover);
                const int cx = (x0 + x1) / 2, cy = ph / 2;
                const int gx0 = cx - g / 2, gy0 = cy - g / 2, gx1 = gx0 + g, gy1 = gy0 + g;

                if (which == DecorButton::Close) {
                    for (int i = 0; i < g; ++i)
                        for (int k = 0; k < t; ++k) {
                            fill(gx0 + i, gy0 + i + k - t / 2, gx0 + i + 1, gy0 + i + k - t / 2 + 1, fg);
                            fill(gx1 - 1 - i, gy0 + i + k - t / 2, gx1 - i, gy0 + i + k - t / 2 + 1, fg);
                        }
                } else if (which == DecorButton::Maximize) {
                    if (maximized) {
                        const int o = std::max(2, g / 4);
                        fill(gx0 + o, gy0, gx1, gy0 + t, fg);
                        fill(gx1 - t, gy0, gx1, gy1 - o, fg);
                        fill(gx0, gy0 + o, gx1 - o, gy0 + o + t, fg);
                        fill(gx0, gy1 - t, gx1 - o, gy1, fg);
                        fill(gx0, gy0 + o, gx0 + t, gy1, fg);
                        fill(gx1 - o - t, gy0 + o, gx1 - o, gy1, fg);
                    } else {
                        fill(gx0, gy0, gx1, gy0 + t, fg);
                        fill(gx0, gy1 - t, gx1, gy1, fg);
                        fill(gx0, gy0, gx0 + t, gy1, fg);
                        fill(gx1 - t, gy0, gx1, gy1, fg);
                    }
                } else {
                    fill(gx0, cy, gx1, cy + t, fg);
                }
            };
            button(0, DecorButton::Close);
            if (resizable) { button(1, DecorButton::Maximize); button(2, DecorButton::Minimize); }
            else button(1, DecorButton::Minimize);
        });

        for (DecorPart& p : m_edges) present_part(p, [](std::uint32_t* px, int pw, int ph) { std::fill(px, px + static_cast<std::size_t>(pw) * ph, 0u); });
        if (m_configured) wl_surface_commit(m_surface);
    }

    void draw_title(std::uint32_t* px, int pw, int ph, std::uint32_t bg, std::uint32_t fg, double s, int buttons_w) noexcept {
        if (m_title.empty()) return;

        try {
            if (!m_title_renderer) {
                m_title_renderer.reset(new graphics::detail::PixelRendererImpl());
                m_title_handle.backend = linux_native::Backend::Wayland;
                m_title_handle.presenter = &m_title_copy;
                m_title_ready = m_title_renderer->initialize(&m_title_handle, static_cast<unsigned int>(pw), static_cast<unsigned int>(ph));
            }
            if (!m_title_ready) return;
            m_title_renderer->resize(static_cast<unsigned int>(pw), static_cast<unsigned int>(ph));
            auto color = [](std::uint32_t v) { return colors::Color(static_cast<std::uint8_t>((v >> 16) & 0xFF), static_cast<std::uint8_t>((v >> 8) & 0xFF), static_cast<std::uint8_t>(v & 0xFF)); };
            m_title_renderer->clear(color(bg));
            text::TextStyle style(13.0 * s, color(fg));
            style.set_bold(true);
            const text::TextMetrics tm = m_title_renderer->measure_text(m_title.c_str(), static_cast<int>(m_title.size()), style);
            const int pad = static_cast<int>(std::lround(12 * s));
            const int avail = std::max(0, pw - buttons_w - pad);
            if (avail <= pad) return;
            int x = (pw - static_cast<int>(tm.width)) / 2;
            if (x + static_cast<int>(tm.width) > avail) x = pad;
            x = std::max(pad, x);
            const int y = std::max(0, (ph - static_cast<int>(tm.height)) / 2);
            m_title_renderer->set_clip_rect(0, 0, static_cast<unsigned int>(avail), static_cast<unsigned int>(ph), RectOrigin::TopLeft);
            m_title_renderer->draw_text(x, y, m_title.c_str(), static_cast<int>(m_title.size()), style);
            m_title_renderer->reset_clip_rect();
            m_title_copy.dst = px;
            m_title_copy.width = pw;
            m_title_copy.height = ph;
            m_title_renderer->present();
            m_title_copy.dst = nullptr;
        } catch (...) {}
    }

    Edge edge_at(wl_surface* s, double x, double y) const noexcept {
        const int corner = kGripSize * 3;
        if (s == m_edges[0].surface) {
            if (y < corner) return Edge::TopLeft;
            if (y > m_edges[0].h - corner) return Edge::BottomLeft;
            return Edge::Left;
        }
        if (s == m_edges[1].surface) {
            if (y < corner) return Edge::TopRight;
            if (y > m_edges[1].h - corner) return Edge::BottomRight;
            return Edge::Right;
        }
        if (s == m_edges[2].surface) {
            if (x < corner) return Edge::BottomLeft;
            if (x > m_edges[2].w - corner) return Edge::BottomRight;
            return Edge::Bottom;
        }
        if (s == m_bar.surface && y < 4.0 && !m_maximized && !m_tiled && m_resizable) {
            if (x < corner) return Edge::TopLeft;
            if (x > m_bar.w - corner) return Edge::TopRight;
            return Edge::Top;
        }
        return Edge::None;
    }

    void ensure_cursor_surface() noexcept {
        if (!m_cursor_surface && m_compositor) m_cursor_surface = wl_compositor_create_surface(m_compositor);
    }

    bool theme_cursor(const char* const* names) noexcept {
        wayland::CursorLib& c = wayland::cursor_lib();
        if (!c.ok || !m_shm || !m_pointer) return false;
        const int ints = std::max(1, static_cast<int>(std::ceil(m_scale - 1e-6)));
        int base = 24;

        try {
            const std::string size = env_string("XCURSOR_SIZE");
            if (!size.empty()) { const int v = std::atoi(size.c_str()); if (v > 0 && v < 512) base = v; }
        } catch (...) {}

        const int want = base * ints;

        if (!m_cursor_theme || m_cursor_theme_size != want) {
            if (m_cursor_theme) { c.theme_destroy(m_cursor_theme); m_cursor_theme = nullptr; }
            std::string theme;
            try { theme = env_string("XCURSOR_THEME"); } catch (...) {}
            m_cursor_theme = c.theme_load(theme.empty() ? nullptr : theme.c_str(), want, m_shm);
            m_cursor_theme_size = want;
        }

        if (!m_cursor_theme) return false;
        wl_cursor* cur = nullptr;
        for (const char* const* n = names; n && *n && !cur; ++n) cur = c.theme_get_cursor(m_cursor_theme, *n);
        if (!cur || cur->image_count == 0) return false;
        wl_cursor_image* img = cur->images[0];
        wl_buffer* buf = c.image_get_buffer(img);
        if (!buf) return false;
        ensure_cursor_surface();
        if (!m_cursor_surface) return false;
        wl_surface_set_buffer_scale(m_cursor_surface, ints);
        wl_surface_attach(m_cursor_surface, buf, 0, 0);
        if (wl_surface_get_version(m_cursor_surface) >= 4) wl_surface_damage_buffer(m_cursor_surface, 0, 0, static_cast<std::int32_t>(img->width), static_cast<std::int32_t>(img->height));
        else wl_surface_damage(m_cursor_surface, 0, 0, static_cast<std::int32_t>(img->width), static_cast<std::int32_t>(img->height));
        wl_surface_commit(m_cursor_surface);
        wl_pointer_set_cursor(m_pointer, m_pointer_serial, m_cursor_surface, static_cast<std::int32_t>(img->hotspot_x) / ints, static_cast<std::int32_t>(img->hotspot_y) / ints);
        return true;
    }

    void set_shape_cursor(SystemCursor kind) noexcept {
        if (!m_pointer) return;
        if (m_cursor_shape) {
            wp_cursor_shape_device_v1_set_shape(m_cursor_shape, m_pointer_serial, cursor_choice(kind).shape);
            return;
        }
        if (!theme_cursor(cursor_choice(kind).names) && kind != SystemCursor::Arrow) theme_cursor(cursor_choice(SystemCursor::Arrow).names);
    }

    void apply_cursor() noexcept {
        if (!m_pointer || !m_pointer_surface) return;

        if (surface_is_decor(m_pointer_surface)) {
            set_shape_cursor(edge_cursor(edge_at(m_pointer_surface, m_decor_x, m_decor_y)));
            return;
        }

        if (m_pointer_surface != m_surface) return;

        if (m_locked || !m_cursor_visible) {
            wl_pointer_set_cursor(m_pointer, m_pointer_serial, nullptr, 0, 0);
            return;
        }

        if (m_custom_cursor && !m_custom_pixels.empty()) {
            ensure_cursor_surface();
            ShmBuffer* b = nullptr;
            try { b = m_cursor_pool.acquire(m_shm, m_custom_w, m_custom_h, kFormatARGB); } catch (...) { b = nullptr; }
            if (!b || !m_cursor_surface) return;
            std::memcpy(b->data, m_custom_pixels.data(), m_custom_pixels.size() * 4u);
            b->busy = true;
            wl_surface_set_buffer_scale(m_cursor_surface, 1);
            wl_surface_attach(m_cursor_surface, b->buffer, 0, 0);
            if (wl_surface_get_version(m_cursor_surface) >= 4) wl_surface_damage_buffer(m_cursor_surface, 0, 0, m_custom_w, m_custom_h);
            else wl_surface_damage(m_cursor_surface, 0, 0, m_custom_w, m_custom_h);
            wl_surface_commit(m_cursor_surface);
            wl_pointer_set_cursor(m_pointer, m_pointer_serial, m_cursor_surface, m_custom_hx, m_custom_hy);
            return;
        }

        set_shape_cursor(m_cursor_kind);
    }

    void update_text_input() noexcept {
        if (!m_text_input) return;
        const bool want = m_text_active && m_ti_focused && m_surface;

        if (want) {
            zwp_text_input_v3_enable(m_text_input);
            zwp_text_input_v3_set_content_type(m_text_input, ZWP_TEXT_INPUT_V3_CONTENT_HINT_NONE, ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_NORMAL);
            zwp_text_input_v3_set_cursor_rectangle(m_text_input, m_ti_rect_x, m_ti_rect_y, m_ti_rect_w, m_ti_rect_h);
            zwp_text_input_v3_commit(m_text_input);
            m_ti_enabled = true;
        } else if (m_ti_enabled) {
            zwp_text_input_v3_disable(m_text_input);
            zwp_text_input_v3_commit(m_text_input);
            m_ti_enabled = false;
        }

        if (m_display) wl_display_flush(m_display);
    }

    bool receive_offer(wl_data_offer* offer, const char* mime, std::string& out) {
        int fds[2];
        if (pipe2(fds, O_CLOEXEC) != 0) return false;
        wl_data_offer_receive(offer, mime, fds[1]);
        ::close(fds[1]);
        wl_display_flush(m_display);
        const bool ok = read_pipe(fds[0], out, 2000);
        ::close(fds[0]);
        return ok;
    }

    void forget_offer(wl_data_offer* offer) noexcept {
        if (!offer) return;
        auto it = m_offers.find(offer);
        if (it == m_offers.end()) return;
        m_offers.erase(it);
        wl_data_offer_destroy(offer);
    }

    bool offer_has(wl_data_offer* offer, const char* mime) const noexcept {
        auto it = m_offers.find(offer);
        if (it == m_offers.end()) return false;
        for (const std::string& m : it->second) if (m == mime) return true;
        return false;
    }

    bool detect_double_click(unsigned long t, unsigned int button, int x, int y) noexcept {
        const int dx = std::abs(x - m_last_click_x);
        const int dy = std::abs(y - m_last_click_y);
        const bool hit = m_last_click_button == button && m_last_click_time != 0 && (t - m_last_click_time) <= kDoubleClickMs && dx <= kDoubleClickSlop && dy <= kDoubleClickSlop;

        if (hit) {
            m_last_click_time   = 0;
            m_last_click_button = 0;
        } else {
            m_last_click_time   = t;
            m_last_click_button = button;
            m_last_click_x = x;
            m_last_click_y = y;
        }

        return hit;
    }

    static bool map_button(std::uint32_t b, unsigned int& out, const char*& name) noexcept {
        switch (b) {
            case BTN_LEFT:   out = 1; name = "LeftMouse";   return true;
            case BTN_RIGHT:  out = 2; name = "RightMouse";  return true;
            case BTN_MIDDLE: out = 3; name = "MiddleMouse"; return true;
            case BTN_SIDE:   out = 4; name = "X1Mouse";     return true;
            case BTN_EXTRA:  out = 5; name = "X2Mouse";     return true;
            case BTN_BACK:   out = 4; name = "X1Mouse";     return true;
            case BTN_FORWARD:out = 5; name = "X2Mouse";     return true;
            default: return false;
        }
    }

    void emit_key(std::uint32_t key, bool pressed, bool repeat) noexcept {
        if (!m_xkb_state) return;
        wayland::XkbLib& x = wayland::xkb();
        const xkb_keycode_t kc = key + 8;
        const xkb_keysym_t sym = x.state_key_get_one_sym(m_xkb_state, kc);
        char ubuf[64];
        int n = x.state_key_get_utf8(m_xkb_state, kc, ubuf, sizeof(ubuf));
        if (n < 0) n = 0;
        if (n >= static_cast<int>(sizeof(ubuf))) n = static_cast<int>(sizeof(ubuf)) - 1;
        std::string text;
        try { text.assign(ubuf, static_cast<std::size_t>(n)); } catch (...) {}
        WindowEvent e;
        e.type = pressed ? WindowEventType::KeyPress : WindowEventType::KeyRelease;
        e.key = static_cast<unsigned int>(sym);
        e.scancode = kc;
        try { e.key_name = key_name_of(sym, text); } catch (...) {}
        e.physical_key = input::key_from_evdev(key);
        const xkb_layout_index_t layout = x.state_key_get_layout(m_xkb_state, kc);
        const xkb_keysym_t* syms = nullptr;
        int count = x.keymap_key_get_syms_by_level(m_xkb_keymap, kc, layout == XKB_LAYOUT_INVALID ? 0 : layout, 0, &syms);
        if (count > 0 && syms) e.logical_key = input::key_from_x11_keysym(syms[0]);
        if (e.logical_key == input::Key::Unknown && layout != 0) {
            count = x.keymap_key_get_syms_by_level(m_xkb_keymap, kc, 0, 0, &syms);
            if (count > 0 && syms) e.logical_key = input::key_from_x11_keysym(syms[0]);
        }
        if (e.logical_key == input::Key::Unknown) e.logical_key = e.physical_key;
        e.mods = xkb_modifiers(m_xkb_state);
        e.repeat = repeat;
        dispatch(e);
        if (!pressed || !m_text_active) return;
        std::string out;

        if (m_compose_state) {
            x.compose_state_feed(m_compose_state, sym);
            const xkb_compose_status st = x.compose_state_get_status(m_compose_state);

            if (st == XKB_COMPOSE_COMPOSING) return;
            if (st == XKB_COMPOSE_CANCELLED) { x.compose_state_reset(m_compose_state); return; }

            if (st == XKB_COMPOSE_COMPOSED) {
                char cbuf[64];
                int cn = x.compose_state_get_utf8(m_compose_state, cbuf, sizeof(cbuf));
                if (cn >= static_cast<int>(sizeof(cbuf))) cn = static_cast<int>(sizeof(cbuf)) - 1;
                if (cn > 0) { try { out.assign(cbuf, static_cast<std::size_t>(cn)); } catch (...) {} }
                x.compose_state_reset(m_compose_state);
            } else {
                out = text;
            }
        } else {
            out = text;
        }

        std::string printable;
        try { for (unsigned char c : out) if (c >= 0x20 && c != 0x7F) printable.push_back(static_cast<char>(c)); } catch (...) { return; }
        if (printable.empty() || has(e.mods, input::Modifiers::Control)) return;
        WindowEvent t;
        t.type = WindowEventType::TextInput;
        t.text = std::move(printable);
        dispatch(t);
    }

    void process_repeat() noexcept {
        if (!m_repeating || m_repeat_rate <= 0 || !m_keyboard_focus) return;
        const auto now = Clock::now();
        const auto interval = std::chrono::microseconds(1000000 / std::max(1, m_repeat_rate));
        if (now < m_repeat_next) return;
        if (now - m_repeat_next > interval * 4) m_repeat_next = now;
        int guard = 0;

        while (m_repeating && now >= m_repeat_next && guard++ < 4) {
            emit_key(m_repeat_key, true, true);
            m_repeat_next += interval;
        }
    }

    void emit_scroll() noexcept {
        if (!m_axis_pending) return;
        m_axis_pending = false;
        float sx = 0.0f, sy = 0.0f;

        if (m_axis_has120) {
            sx = static_cast<float>(m_axis_v120_x) / 120.0f;
            sy = static_cast<float>(-m_axis_v120_y) / 120.0f;
        } else if (m_axis_has_discrete) {
            sx = static_cast<float>(m_axis_discrete_x);
            sy = static_cast<float>(-m_axis_discrete_y);
        } else {
            sx = static_cast<float>(m_axis_x / 10.0);
            sy = static_cast<float>(-m_axis_y / 10.0);
        }

        m_axis_x = m_axis_y = 0.0;
        m_axis_v120_x = m_axis_v120_y = 0;
        m_axis_discrete_x = m_axis_discrete_y = 0;
        m_axis_has120 = m_axis_has_discrete = false;
        if (sx == 0.0f && sy == 0.0f) return;
        WindowEvent e;
        e.type = WindowEventType::MouseScroll;
        e.x = clamp_coord(m_px);
        e.y = clamp_coord(m_py);
        e.fx = static_cast<float>(m_px);
        e.fy = static_cast<float>(m_py);
        e.scroll_x = sx;
        e.scroll_y = sy;
        e.mods = xkb_modifiers(m_xkb_state);
        m_wheel_acc += sy;
        const double whole = m_wheel_acc >= 0.0 ? std::floor(m_wheel_acc) : std::ceil(m_wheel_acc);
        e.scroll_delta = static_cast<int>(whole);
        m_wheel_acc -= whole;
        dispatch(e);
    }

    void decor_button_press(std::uint32_t serial, std::uint32_t time, std::uint32_t button) noexcept {
        if (!m_toplevel || !m_seat) return;
        const Edge edge = edge_at(m_pointer_surface, m_decor_x, m_decor_y);

        if (button == BTN_RIGHT && m_pointer_surface == m_bar.surface) {
            xdg_toplevel_show_window_menu(m_toplevel, m_seat, serial, static_cast<std::int32_t>(m_decor_x), static_cast<std::int32_t>(m_decor_y - kBarHeight));
            return;
        }

        if (button != BTN_LEFT) return;

        if (edge != Edge::None) {
            xdg_toplevel_resize(m_toplevel, m_seat, serial, edge_to_xdg(edge));
            return;
        }

        if (m_pointer_surface != m_bar.surface) return;
        const DecorButton b = button_at(m_decor_x, m_decor_y);

        if (b != DecorButton::None) {
            m_pressed_button = b;
            return;
        }

        if (m_bar_last_click != 0 && time - m_bar_last_click <= kDoubleClickMs) {
            m_bar_last_click = 0;
            if (m_resizable) {
                if (m_maximized) xdg_toplevel_unset_maximized(m_toplevel);
                else xdg_toplevel_set_maximized(m_toplevel);
            }
            return;
        }

        m_bar_last_click = time;
        xdg_toplevel_move(m_toplevel, m_seat, serial);
    }

    void decor_button_release(std::uint32_t button) noexcept {
        if (button != BTN_LEFT || m_pressed_button == DecorButton::None) return;
        const DecorButton pressed = m_pressed_button;
        m_pressed_button = DecorButton::None;
        if (m_pointer_surface != m_bar.surface || button_at(m_decor_x, m_decor_y) != pressed) return;

        if (pressed == DecorButton::Close) {
            WindowEvent e;
            e.type = WindowEventType::WindowClose;
            dispatch(e);
            close();
        } else if (pressed == DecorButton::Maximize) {
            if (m_maximized) xdg_toplevel_unset_maximized(m_toplevel);
            else xdg_toplevel_set_maximized(m_toplevel);
        } else if (pressed == DecorButton::Minimize) {
            xdg_toplevel_set_minimized(m_toplevel);
        }
    }

    void bind_seat_extras() noexcept {
        if (m_pointer && m_cursor_shape_mgr && !m_cursor_shape) m_cursor_shape = wp_cursor_shape_manager_v1_get_pointer(m_cursor_shape_mgr, m_pointer);

        if (m_pointer && m_relative_mgr && !m_relative) {
            m_relative = zwp_relative_pointer_manager_v1_get_relative_pointer(m_relative_mgr, m_pointer);
            static const zwp_relative_pointer_v1_listener rl = { &WaylandWindow::on_relative_motion };
            if (m_relative) zwp_relative_pointer_v1_add_listener(m_relative, &rl, this);
        }

        if (m_seat && m_ddm && !m_data_device) {
            m_data_device = wl_data_device_manager_get_data_device(m_ddm, m_seat);
            static const wl_data_device_listener dl = {
                &WaylandWindow::on_dd_data_offer, &WaylandWindow::on_dd_enter, &WaylandWindow::on_dd_leave,
                &WaylandWindow::on_dd_motion, &WaylandWindow::on_dd_drop, &WaylandWindow::on_dd_selection
            };
            if (m_data_device) wl_data_device_add_listener(m_data_device, &dl, this);
        }

        if (m_seat && m_text_input_mgr && !m_text_input) {
            m_text_input = zwp_text_input_manager_v3_get_text_input(m_text_input_mgr, m_seat);
            static const zwp_text_input_v3_listener tl = {
                &WaylandWindow::on_ti_enter, &WaylandWindow::on_ti_leave, &WaylandWindow::on_ti_preedit,
                &WaylandWindow::on_ti_commit, &WaylandWindow::on_ti_delete, &WaylandWindow::on_ti_done
            };
            if (m_text_input) zwp_text_input_v3_add_listener(m_text_input, &tl, this);
        }
    }

    void add_output(std::uint32_t name, std::uint32_t version) {
        std::unique_ptr<OutputInfo> info(new OutputInfo());
        info->name = name;
        info->output = static_cast<wl_output*>(wl_registry_bind(m_registry, name, &wl_output_interface, std::min<std::uint32_t>(version, 4)));
        if (!info->output) return;
        static const wl_output_listener ol = {
            &WaylandWindow::on_output_geometry, &WaylandWindow::on_output_mode, &WaylandWindow::on_output_done,
            &WaylandWindow::on_output_scale, &WaylandWindow::on_output_name, &WaylandWindow::on_output_description
        };
        wl_output_add_listener(info->output, &ol, info.get());
        m_outputs.push_back(std::move(info));
    }

    static void on_global(void* data, wl_registry* reg, std::uint32_t name, const char* iface, std::uint32_t version) {
        WaylandWindow* w = self(data);
        auto is = [iface](const wl_interface& i) { return std::strcmp(iface, i.name) == 0; };
        auto bind = [&](const wl_interface& i, std::uint32_t max) { return wl_registry_bind(reg, name, &i, std::min(version, max)); };

        try {
            if (is(wl_compositor_interface) && !w->m_compositor) {
                w->m_compositor_ver = std::min<std::uint32_t>(version, 6);
                w->m_compositor = static_cast<wl_compositor*>(bind(wl_compositor_interface, 6));
            } else if (is(wl_subcompositor_interface) && !w->m_subcompositor) {
                w->m_subcompositor = static_cast<wl_subcompositor*>(bind(wl_subcompositor_interface, 1));
            } else if (is(wl_shm_interface) && !w->m_shm) {
                w->m_shm = static_cast<wl_shm*>(bind(wl_shm_interface, 1));
            } else if (is(xdg_wm_base_interface) && !w->m_wm_base) {
                w->m_wm_base = static_cast<xdg_wm_base*>(bind(xdg_wm_base_interface, 6));
                static const xdg_wm_base_listener bl = { &WaylandWindow::on_ping };
                xdg_wm_base_add_listener(w->m_wm_base, &bl, w);
            } else if (is(wl_seat_interface) && !w->m_seat) {
                w->m_seat_ver = std::min<std::uint32_t>(version, 9);
                w->m_seat = static_cast<wl_seat*>(bind(wl_seat_interface, 9));
                static const wl_seat_listener sl = { &WaylandWindow::on_seat_capabilities, &WaylandWindow::on_seat_name };
                wl_seat_add_listener(w->m_seat, &sl, w);
            } else if (is(wl_data_device_manager_interface) && !w->m_ddm) {
                w->m_ddm_ver = std::min<std::uint32_t>(version, 3);
                w->m_ddm = static_cast<wl_data_device_manager*>(bind(wl_data_device_manager_interface, 3));
            } else if (is(zxdg_decoration_manager_v1_interface) && !w->m_decoration_mgr) {
                w->m_decoration_mgr = static_cast<zxdg_decoration_manager_v1*>(bind(zxdg_decoration_manager_v1_interface, 1));
            } else if (is(wp_viewporter_interface) && !w->m_viewporter) {
                w->m_viewporter = static_cast<wp_viewporter*>(bind(wp_viewporter_interface, 1));
            } else if (is(wp_fractional_scale_manager_v1_interface) && !w->m_fractional_mgr) {
                w->m_fractional_mgr = static_cast<wp_fractional_scale_manager_v1*>(bind(wp_fractional_scale_manager_v1_interface, 1));
            } else if (is(wp_cursor_shape_manager_v1_interface) && !w->m_cursor_shape_mgr) {
                w->m_cursor_shape_mgr = static_cast<wp_cursor_shape_manager_v1*>(bind(wp_cursor_shape_manager_v1_interface, 1));
            } else if (is(zwp_relative_pointer_manager_v1_interface) && !w->m_relative_mgr) {
                w->m_relative_mgr = static_cast<zwp_relative_pointer_manager_v1*>(bind(zwp_relative_pointer_manager_v1_interface, 1));
            } else if (is(zwp_pointer_constraints_v1_interface) && !w->m_constraints) {
                w->m_constraints = static_cast<zwp_pointer_constraints_v1*>(bind(zwp_pointer_constraints_v1_interface, 1));
            } else if (is(zwp_text_input_manager_v3_interface) && !w->m_text_input_mgr) {
                w->m_text_input_mgr = static_cast<zwp_text_input_manager_v3*>(bind(zwp_text_input_manager_v3_interface, 1));
            } else if (is(xdg_activation_v1_interface) && !w->m_activation) {
                w->m_activation = static_cast<xdg_activation_v1*>(bind(xdg_activation_v1_interface, 1));
            } else if (is(xdg_toplevel_icon_manager_v1_interface) && !w->m_icon_mgr) {
                w->m_icon_mgr = static_cast<xdg_toplevel_icon_manager_v1*>(bind(xdg_toplevel_icon_manager_v1_interface, 1));
                static const xdg_toplevel_icon_manager_v1_listener il = { &WaylandWindow::on_icon_size, &WaylandWindow::on_icon_done };
                xdg_toplevel_icon_manager_v1_add_listener(w->m_icon_mgr, &il, w);
            } else if (is(wl_output_interface)) {
                w->add_output(name, version);
            }
        } catch (...) {}

        w->bind_seat_extras();
    }

    static void on_global_remove(void* data, wl_registry*, std::uint32_t name) {
        WaylandWindow* w = self(data);

        for (std::size_t i = 0; i < w->m_outputs.size(); ++i) {
            if (w->m_outputs[i]->name != name) continue;
            wl_output* o = w->m_outputs[i]->output;
            w->m_entered.erase(std::remove(w->m_entered.begin(), w->m_entered.end(), o), w->m_entered.end());
            w->destroy_output(*w->m_outputs[i]);
            w->m_outputs.erase(w->m_outputs.begin() + static_cast<std::ptrdiff_t>(i));
            WindowEvent e;
            e.type = WindowEventType::MonitorsChanged;
            w->dispatch(e);
            w->recompute_scale();
            return;
        }
    }

    static void on_icon_size(void*, xdg_toplevel_icon_manager_v1*, std::int32_t) {}
    static void on_icon_done(void*, xdg_toplevel_icon_manager_v1*) {}

    static void on_output_geometry(void* data, wl_output*, std::int32_t x, std::int32_t y, std::int32_t mw, std::int32_t mh, std::int32_t, const char*, const char*, std::int32_t) {
        OutputInfo* o = static_cast<OutputInfo*>(data);
        if (!o->has_logical_pos) { o->x = x; o->y = y; }
        o->mm_w = mw;
        o->mm_h = mh;
    }

    static void on_output_mode(void* data, wl_output*, std::uint32_t flags, std::int32_t w, std::int32_t h, std::int32_t refresh) {
        if (!(flags & WL_OUTPUT_MODE_CURRENT)) return;
        OutputInfo* o = static_cast<OutputInfo*>(data);
        o->mode_w = w;
        o->mode_h = h;
        o->refresh_mhz = refresh;
    }

    static void on_output_done(void*, wl_output*) {}

    static void on_output_scale(void* data, wl_output*, std::int32_t factor) {
        static_cast<OutputInfo*>(data)->scale = std::max(1, factor);
    }

    static void on_output_name(void* data, wl_output*, const char* name) {
        try { static_cast<OutputInfo*>(data)->connector = name ? name : ""; } catch (...) {}
    }

    static void on_output_description(void* data, wl_output*, const char* desc) {
        try { static_cast<OutputInfo*>(data)->description = desc ? desc : ""; } catch (...) {}
    }

    static void on_ping(void*, xdg_wm_base* base, std::uint32_t serial) { xdg_wm_base_pong(base, serial); }

    static void on_surface_enter(void* data, wl_surface*, wl_output* output) {
        WaylandWindow* w = self(data);
        try { if (std::find(w->m_entered.begin(), w->m_entered.end(), output) == w->m_entered.end()) w->m_entered.push_back(output); } catch (...) {}
        if (!w->m_scale120 && w->m_preferred_int_scale == 0) w->recompute_scale();
    }

    static void on_surface_leave(void* data, wl_surface*, wl_output* output) {
        WaylandWindow* w = self(data);
        w->m_entered.erase(std::remove(w->m_entered.begin(), w->m_entered.end(), output), w->m_entered.end());
        if (!w->m_scale120 && w->m_preferred_int_scale == 0) w->recompute_scale();
    }

    static void on_surface_preferred_scale(void* data, wl_surface*, std::int32_t factor) {
        WaylandWindow* w = self(data);
        w->m_preferred_int_scale = std::max(1, factor);
        if (!w->m_scale120) w->recompute_scale();
    }

    static void on_surface_preferred_transform(void*, wl_surface*, std::uint32_t) {}

    static void on_fractional_scale(void* data, wp_fractional_scale_v1*, std::uint32_t scale) {
        WaylandWindow* w = self(data);
        w->m_scale120 = scale;
        w->recompute_scale();
    }

    static void on_decoration_configure(void* data, zxdg_toplevel_decoration_v1*, std::uint32_t mode) {
        WaylandWindow* w = self(data);
        const bool csd = mode == ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE && w->m_subcompositor != nullptr;
        if (csd == w->m_csd) return;
        w->m_csd = csd;
        w->apply_size_limits();
        w->update_geometry();
    }

    static void on_toplevel_configure(void* data, xdg_toplevel*, std::int32_t width, std::int32_t height, wl_array* states) {
        WaylandWindow* w = self(data);
        w->m_pending_w = width;
        w->m_pending_h = height;
        w->m_pending_max = w->m_pending_full = w->m_pending_active = w->m_pending_resizing = w->m_pending_tiled = w->m_pending_suspended = false;
        if (!states) return;
        const std::uint32_t* s = static_cast<const std::uint32_t*>(states->data);
        const std::size_t n = states->size / sizeof(std::uint32_t);

        for (std::size_t i = 0; i < n; ++i) {
            switch (s[i]) {
                case XDG_TOPLEVEL_STATE_MAXIMIZED:    w->m_pending_max = true; break;
                case XDG_TOPLEVEL_STATE_FULLSCREEN:   w->m_pending_full = true; break;
                case XDG_TOPLEVEL_STATE_ACTIVATED:    w->m_pending_active = true; break;
                case XDG_TOPLEVEL_STATE_RESIZING:     w->m_pending_resizing = true; break;
                case XDG_TOPLEVEL_STATE_TILED_LEFT:
                case XDG_TOPLEVEL_STATE_TILED_RIGHT:
                case XDG_TOPLEVEL_STATE_TILED_TOP:
                case XDG_TOPLEVEL_STATE_TILED_BOTTOM: w->m_pending_tiled = true; break;
                case XDG_TOPLEVEL_STATE_SUSPENDED:    w->m_pending_suspended = true; break;
                default: break;
            }
        }
    }

    static void on_toplevel_close(void* data, xdg_toplevel*) {
        WaylandWindow* w = self(data);
        WindowEvent e;
        e.type = WindowEventType::WindowClose;
        w->dispatch(e);
        w->close();
    }

    static void on_toplevel_bounds(void*, xdg_toplevel*, std::int32_t, std::int32_t) {}
    static void on_toplevel_capabilities(void*, xdg_toplevel*, wl_array*) {}

    static void on_xdg_surface_configure(void* data, xdg_surface* xs, std::uint32_t serial) {
        WaylandWindow* w = self(data);
        xdg_surface_ack_configure(xs, serial);
        w->apply_configure();
    }

    void apply_configure() noexcept {
        const bool was_max = m_maximized, was_full = m_fullscreen, was_active = m_activated, was_suspended = m_suspended, was_tiled = m_tiled;
        m_maximized = m_pending_max;
        m_fullscreen = m_pending_full;
        m_activated = m_pending_active;
        m_tiled = m_pending_tiled;
        m_suspended = m_pending_suspended;
        if (m_fullscreen && m_mode == WindowMode::Windowed) m_mode = WindowMode::Fullscreen;
        if (!m_fullscreen && was_full) m_mode = WindowMode::Windowed;
        const int bar = bar_height();
        const bool forced = m_maximized || m_fullscreen || m_tiled || m_pending_resizing;
        const bool fresh = m_pending_w != m_last_cfg_w || m_pending_h != m_last_cfg_h;

        if (m_pending_w > 0 && m_pending_h > 0 && (forced || fresh || !m_configured)) {
            int lw = m_pending_w;
            int lh = std::max(1, m_pending_h - bar);

            if (!forced) {
                if (!m_resizable) { lw = m_logical_w; lh = m_logical_h; }
                if (m_min_w) lw = std::max(lw, to_logical(m_min_w));
                if (m_min_h) lh = std::max(lh, to_logical(m_min_h));
            }

            m_logical_w = lw;
            m_logical_h = lh;
        }

        m_last_cfg_w = m_pending_w;
        m_last_cfg_h = m_pending_h;
        m_configured = true;
        update_geometry();
        refresh_size();
        WindowEvent e;

        if (m_maximized != was_max) {
            e.type = m_maximized ? WindowEventType::WindowMaximize : WindowEventType::WindowRestore;
            dispatch(e);
        }

        if (m_suspended != was_suspended) {
            e.type = m_suspended ? WindowEventType::WindowMinimize : WindowEventType::WindowRestore;
            dispatch(e);
        }

        if (m_csd && (m_activated != was_active || m_maximized != was_max || m_tiled != was_tiled)) layout_decorations();
        m_need_paint = true;
    }

    static void on_activation_done(void* data, xdg_activation_token_v1* tok, const char* token) {
        WaylandWindow* w = self(data);
        if (w->m_activation && w->m_surface && token) xdg_activation_v1_activate(w->m_activation, token, w->m_surface);
        xdg_activation_token_v1_destroy(tok);
        if (w->m_activation_token == tok) w->m_activation_token = nullptr;
    }

    static void on_seat_capabilities(void* data, wl_seat* seat, std::uint32_t caps) {
        WaylandWindow* w = self(data);

        if ((caps & WL_SEAT_CAPABILITY_POINTER) && !w->m_pointer) {
            w->m_pointer = wl_seat_get_pointer(seat);
            static const wl_pointer_listener pl = {
                &WaylandWindow::on_pointer_enter, &WaylandWindow::on_pointer_leave, &WaylandWindow::on_pointer_motion,
                &WaylandWindow::on_pointer_button, &WaylandWindow::on_pointer_axis, &WaylandWindow::on_pointer_frame,
                &WaylandWindow::on_pointer_axis_source, &WaylandWindow::on_pointer_axis_stop, &WaylandWindow::on_pointer_axis_discrete,
                &WaylandWindow::on_pointer_axis_value120, &WaylandWindow::on_pointer_axis_direction
            };
            wl_pointer_add_listener(w->m_pointer, &pl, w);
        } else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && w->m_pointer) {
            w->release_lock();
            if (w->m_relative) { zwp_relative_pointer_v1_destroy(w->m_relative); w->m_relative = nullptr; }
            if (w->m_cursor_shape) { wp_cursor_shape_device_v1_destroy(w->m_cursor_shape); w->m_cursor_shape = nullptr; }
            if (w->m_seat_ver >= 3) wl_pointer_release(w->m_pointer); else wl_pointer_destroy(w->m_pointer);
            w->m_pointer = nullptr;
            w->m_pointer_surface = nullptr;
        }

        if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !w->m_keyboard) {
            w->m_keyboard = wl_seat_get_keyboard(seat);
            static const wl_keyboard_listener kl = {
                &WaylandWindow::on_keymap, &WaylandWindow::on_key_enter, &WaylandWindow::on_key_leave,
                &WaylandWindow::on_key, &WaylandWindow::on_modifiers, &WaylandWindow::on_repeat_info
            };
            wl_keyboard_add_listener(w->m_keyboard, &kl, w);
        } else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && w->m_keyboard) {
            if (w->m_seat_ver >= 3) wl_keyboard_release(w->m_keyboard); else wl_keyboard_destroy(w->m_keyboard);
            w->m_keyboard = nullptr;
            w->m_repeating = false;
        }

        if ((caps & WL_SEAT_CAPABILITY_TOUCH) && !w->m_touch) {
            w->m_touch = wl_seat_get_touch(seat);
            static const wl_touch_listener tl = {
                &WaylandWindow::on_touch_down, &WaylandWindow::on_touch_up, &WaylandWindow::on_touch_motion,
                &WaylandWindow::on_touch_frame, &WaylandWindow::on_touch_cancel, &WaylandWindow::on_touch_shape,
                &WaylandWindow::on_touch_orientation
            };
            wl_touch_add_listener(w->m_touch, &tl, w);
        } else if (!(caps & WL_SEAT_CAPABILITY_TOUCH) && w->m_touch) {
            if (w->m_seat_ver >= 3) wl_touch_release(w->m_touch); else wl_touch_destroy(w->m_touch);
            w->m_touch = nullptr;
        }

        w->bind_seat_extras();
    }

    static void on_seat_name(void*, wl_seat*, const char*) {}

    static void on_pointer_enter(void* data, wl_pointer*, std::uint32_t serial, wl_surface* surface, wl_fixed_t sx, wl_fixed_t sy) {
        WaylandWindow* w = self(data);
        w->m_pointer_serial = serial;
        w->m_pointer_surface = surface;

        if (w->surface_is_decor(surface)) {
            w->m_decor_x = wl_fixed_to_double(sx);
            w->m_decor_y = wl_fixed_to_double(sy);
            w->decor_hover();
        } else if (surface == w->m_surface) {
            w->m_px = wl_fixed_to_double(sx) * w->m_scale;
            w->m_py = wl_fixed_to_double(sy) * w->m_scale;
            w->m_have_pos = true;
        }

        w->m_applied_cursor = SystemCursor::Count;
        w->apply_cursor();
    }

    static void on_pointer_leave(void* data, wl_pointer*, std::uint32_t serial, wl_surface* surface) {
        WaylandWindow* w = self(data);
        w->m_pointer_serial = serial;
        if (surface && surface == w->m_bar.surface && w->m_hover_button != DecorButton::None) {
            w->m_hover_button = DecorButton::None;
            w->draw_decorations();
        }
        w->m_pointer_surface = nullptr;
    }

    void decor_hover() noexcept {
        const DecorButton b = m_pointer_surface == m_bar.surface ? button_at(m_decor_x, m_decor_y) : DecorButton::None;
        if (b != m_hover_button) {
            m_hover_button = b;
            draw_decorations();
        }
        set_shape_cursor(edge_cursor(edge_at(m_pointer_surface, m_decor_x, m_decor_y)));
    }

    static void on_pointer_motion(void* data, wl_pointer*, std::uint32_t, wl_fixed_t sx, wl_fixed_t sy) {
        WaylandWindow* w = self(data);

        if (w->surface_is_decor(w->m_pointer_surface)) {
            w->m_decor_x = wl_fixed_to_double(sx);
            w->m_decor_y = wl_fixed_to_double(sy);
            w->decor_hover();
            return;
        }

        if (w->m_pointer_surface != w->m_surface) return;
        const double nx = wl_fixed_to_double(sx) * w->m_scale;
        const double ny = wl_fixed_to_double(sy) * w->m_scale;

        if (w->m_locked && w->m_relative) {
            w->m_px = nx;
            w->m_py = ny;
            return;
        }

        WindowEvent e;
        e.type = WindowEventType::MouseMove;
        e.dx = w->m_have_pos ? static_cast<int>(std::lround(nx) - std::lround(w->m_px)) : 0;
        e.dy = w->m_have_pos ? static_cast<int>(std::lround(ny) - std::lround(w->m_py)) : 0;
        w->m_px = nx;
        w->m_py = ny;
        w->m_have_pos = true;
        e.x = clamp_coord(nx);
        e.y = clamp_coord(ny);
        e.fx = static_cast<float>(nx);
        e.fy = static_cast<float>(ny);
        e.mods = xkb_modifiers(w->m_xkb_state);
        w->dispatch(e);
    }

    static void on_pointer_button(void* data, wl_pointer*, std::uint32_t serial, std::uint32_t time, std::uint32_t button, std::uint32_t state) {
        WaylandWindow* w = self(data);
        w->m_last_serial = serial;
        const bool pressed = state == WL_POINTER_BUTTON_STATE_PRESSED;

        if (w->surface_is_decor(w->m_pointer_surface)) {
            if (pressed) w->decor_button_press(serial, time, button);
            else w->decor_button_release(button);
            wl_display_flush(w->m_display);
            return;
        }

        if (w->m_pointer_surface != w->m_surface) return;
        unsigned int b = 0;
        const char* name = "";
        if (!map_button(button, b, name)) return;
        WindowEvent e;
        e.x = clamp_coord(w->m_px);
        e.y = clamp_coord(w->m_py);
        e.fx = static_cast<float>(w->m_px);
        e.fy = static_cast<float>(w->m_py);
        e.mods = xkb_modifiers(w->m_xkb_state);
        e.button = b;
        e.key = b;
        e.key_name = name;
        e.type = pressed ? WindowEventType::MouseClick : WindowEventType::MouseRelease;
        w->dispatch(e);

        if (pressed && w->detect_double_click(time, b, static_cast<int>(w->m_px), static_cast<int>(w->m_py))) {
            e.type = WindowEventType::MouseDoubleClick;
            w->dispatch(e);
        }
    }

    static void on_pointer_axis(void* data, wl_pointer* p, std::uint32_t, std::uint32_t axis, wl_fixed_t value) {
        WaylandWindow* w = self(data);
        if (w->m_pointer_surface != w->m_surface) return;
        if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) w->m_axis_y += wl_fixed_to_double(value);
        else w->m_axis_x += wl_fixed_to_double(value);
        w->m_axis_pending = true;
        if (wl_pointer_get_version(p) < 5) w->emit_scroll();
    }

    static void on_pointer_frame(void* data, wl_pointer*) { self(data)->emit_scroll(); }
    static void on_pointer_axis_source(void*, wl_pointer*, std::uint32_t) {}
    static void on_pointer_axis_stop(void*, wl_pointer*, std::uint32_t, std::uint32_t) {}

    static void on_pointer_axis_discrete(void* data, wl_pointer*, std::uint32_t axis, std::int32_t discrete) {
        WaylandWindow* w = self(data);
        if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) w->m_axis_discrete_y += discrete;
        else w->m_axis_discrete_x += discrete;
        w->m_axis_has_discrete = true;
    }

    static void on_pointer_axis_value120(void* data, wl_pointer*, std::uint32_t axis, std::int32_t v120) {
        WaylandWindow* w = self(data);
        if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) w->m_axis_v120_y += v120;
        else w->m_axis_v120_x += v120;
        w->m_axis_has120 = true;
    }

    static void on_pointer_axis_direction(void*, wl_pointer*, std::uint32_t, std::uint32_t) {}

    static void on_relative_motion(void* data, zwp_relative_pointer_v1*, std::uint32_t, std::uint32_t, wl_fixed_t, wl_fixed_t, wl_fixed_t dxu, wl_fixed_t dyu) {
        WaylandWindow* w = self(data);
        if (!w->m_locked) return;
        w->m_rel_rem_x += wl_fixed_to_double(dxu);
        w->m_rel_rem_y += wl_fixed_to_double(dyu);
        WindowEvent e;
        e.type = WindowEventType::MouseMove;
        e.dx = static_cast<int>(std::trunc(w->m_rel_rem_x));
        e.dy = static_cast<int>(std::trunc(w->m_rel_rem_y));
        w->m_rel_rem_x -= e.dx;
        w->m_rel_rem_y -= e.dy;
        if (e.dx == 0 && e.dy == 0) return;
        e.x = clamp_coord(w->m_px);
        e.y = clamp_coord(w->m_py);
        e.fx = static_cast<float>(w->m_px);
        e.fy = static_cast<float>(w->m_py);
        e.mods = xkb_modifiers(w->m_xkb_state);
        w->dispatch(e);
    }

    static void on_pointer_locked(void*, zwp_locked_pointer_v1*) {}
    static void on_pointer_unlocked(void*, zwp_locked_pointer_v1*) {}

    static void on_keymap(void* data, wl_keyboard*, std::uint32_t format, std::int32_t fd, std::uint32_t size) {
        WaylandWindow* w = self(data);
        wayland::XkbLib& x = wayland::xkb();

        if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 || !w->m_xkb_context || size == 0) {
            ::close(fd);
            return;
        }

        void* map = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
        ::close(fd);
        if (map == MAP_FAILED) return;
        xkb_keymap* km = x.keymap_new_from_string(w->m_xkb_context, static_cast<const char*>(map), XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
        munmap(map, size);
        if (!km) return;
        xkb_state* st = x.state_new(km);
        if (!st) { x.keymap_unref(km); return; }
        if (w->m_xkb_state) x.state_unref(w->m_xkb_state);
        if (w->m_xkb_keymap) x.keymap_unref(w->m_xkb_keymap);
        w->m_xkb_keymap = km;
        w->m_xkb_state = st;
    }

    static void on_key_enter(void* data, wl_keyboard*, std::uint32_t serial, wl_surface* surface, wl_array*) {
        WaylandWindow* w = self(data);
        w->m_last_serial = serial;
        if (surface != w->m_surface && !w->surface_is_decor(surface)) return;
        w->m_keyboard_focus = true;
        WindowEvent e;
        e.type = WindowEventType::WindowFocus;
        w->dispatch(e);
    }

    static void on_key_leave(void* data, wl_keyboard*, std::uint32_t serial, wl_surface*) {
        WaylandWindow* w = self(data);
        w->m_last_serial = serial;
        if (!w->m_keyboard_focus) return;
        w->m_keyboard_focus = false;
        w->m_repeating = false;
        w->m_keys_down.clear();
        if (w->m_compose_state) wayland::xkb().compose_state_reset(w->m_compose_state);
        if (w->m_locked) w->set_cursor_locked(false);
        WindowEvent e;
        e.type = WindowEventType::WindowBlur;
        w->dispatch(e);
    }

    static void on_key(void* data, wl_keyboard*, std::uint32_t serial, std::uint32_t, std::uint32_t key, std::uint32_t state) {
        WaylandWindow* w = self(data);
        w->m_last_serial = serial;
        if (!w->m_keyboard_focus || !w->m_xkb_state) return;
        const bool pressed = state == WL_KEYBOARD_KEY_STATE_PRESSED;

        if (pressed) {
            bool repeat = false;
            try { repeat = !w->m_keys_down.insert(key).second; } catch (...) {}
            w->emit_key(key, true, repeat);

            if (w->m_xkb_keymap && wayland::xkb().keymap_key_repeats(w->m_xkb_keymap, key + 8) && w->m_repeat_rate > 0) {
                w->m_repeat_key = key;
                w->m_repeating = true;
                w->m_repeat_next = Clock::now() + std::chrono::milliseconds(std::max(0, w->m_repeat_delay));
            }
        } else {
            w->m_keys_down.erase(key);
            if (w->m_repeating && w->m_repeat_key == key) w->m_repeating = false;
            w->emit_key(key, false, false);
        }
    }

    static void on_modifiers(void* data, wl_keyboard*, std::uint32_t, std::uint32_t dep, std::uint32_t lat, std::uint32_t lock, std::uint32_t group) {
        WaylandWindow* w = self(data);
        if (w->m_xkb_state) wayland::xkb().state_update_mask(w->m_xkb_state, dep, lat, lock, 0, 0, group);
    }

    static void on_repeat_info(void* data, wl_keyboard*, std::int32_t rate, std::int32_t delay) {
        WaylandWindow* w = self(data);
        w->m_repeat_rate = rate;
        w->m_repeat_delay = delay;
        if (rate <= 0) w->m_repeating = false;
    }

    void touch_emulate(int kind, std::int32_t id, double x, double y) noexcept {
        if (!m_touch_emulate) return;
        if (kind == 0 && m_touch_primary < 0) m_touch_primary = id;
        if (id != m_touch_primary) return;
        WindowEvent m;
        m.x = clamp_coord(x);
        m.y = clamp_coord(y);
        m.fx = static_cast<float>(x);
        m.fy = static_cast<float>(y);
        m.pointer = input::PointerType::Touch;

        if (kind == 1) {
            m.type = WindowEventType::MouseMove;
            if (!m_have_ref) { m_ref_x = x; m_ref_y = y; m_have_ref = true; }
            m.dx = static_cast<int>(std::lround(x) - std::lround(m_ref_x));
            m.dy = static_cast<int>(std::lround(y) - std::lround(m_ref_y));
            m_ref_x = x;
            m_ref_y = y;
            dispatch(m);
            return;
        }

        m.button = 1;
        m.key = 1;
        m.key_name = "LeftMouse";
        m.type = kind == 0 ? WindowEventType::MouseClick : WindowEventType::MouseRelease;
        m_ref_x = x;
        m_ref_y = y;
        m_have_ref = true;
        dispatch(m);
        if (kind == 2) m_touch_primary = -1;
    }

    void touch_event(WindowEventType type, std::int32_t id, double x, double y) noexcept {
        WindowEvent e;
        e.type = type;
        e.pointer = input::PointerType::Touch;
        e.pointer_id = id;
        e.fx = static_cast<float>(x);
        e.fy = static_cast<float>(y);
        e.x = clamp_coord(x);
        e.y = clamp_coord(y);
        e.pressure = type == WindowEventType::TouchUp ? 0.0f : 1.0f;
        e.in_contact = type != WindowEventType::TouchUp;
        dispatch(e);
    }

    static void on_touch_down(void* data, wl_touch*, std::uint32_t serial, std::uint32_t, wl_surface* surface, std::int32_t id, wl_fixed_t fx, wl_fixed_t fy) {
        WaylandWindow* w = self(data);
        w->m_last_serial = serial;
        if (surface != w->m_surface) return;
        const double x = wl_fixed_to_double(fx) * w->m_scale, y = wl_fixed_to_double(fy) * w->m_scale;
        try { w->m_touches.push_back({ id, x, y }); } catch (...) {}
        w->touch_event(WindowEventType::TouchDown, id, x, y);
        w->touch_emulate(0, id, x, y);
    }

    static void on_touch_up(void* data, wl_touch*, std::uint32_t serial, std::uint32_t, std::int32_t id) {
        WaylandWindow* w = self(data);
        w->m_last_serial = serial;

        for (std::size_t i = 0; i < w->m_touches.size(); ++i) {
            if (w->m_touches[i].id != id) continue;
            const TouchPoint t = w->m_touches[i];
            w->m_touches.erase(w->m_touches.begin() + static_cast<std::ptrdiff_t>(i));
            w->touch_event(WindowEventType::TouchUp, id, t.x, t.y);
            w->touch_emulate(2, id, t.x, t.y);
            return;
        }
    }

    static void on_touch_motion(void* data, wl_touch*, std::uint32_t, std::int32_t id, wl_fixed_t fx, wl_fixed_t fy) {
        WaylandWindow* w = self(data);
        const double x = wl_fixed_to_double(fx) * w->m_scale, y = wl_fixed_to_double(fy) * w->m_scale;

        for (TouchPoint& t : w->m_touches) {
            if (t.id != id) continue;
            t.x = x;
            t.y = y;
            w->touch_event(WindowEventType::TouchMove, id, x, y);
            w->touch_emulate(1, id, x, y);
            return;
        }
    }

    static void on_touch_frame(void*, wl_touch*) {}

    static void on_touch_cancel(void* data, wl_touch*) {
        WaylandWindow* w = self(data);
        for (const TouchPoint& t : w->m_touches) w->touch_event(WindowEventType::TouchCancel, t.id, t.x, t.y);
        w->m_touches.clear();
        w->m_touch_primary = -1;
    }

    static void on_touch_shape(void*, wl_touch*, std::int32_t, wl_fixed_t, wl_fixed_t) {}
    static void on_touch_orientation(void*, wl_touch*, std::int32_t, wl_fixed_t) {}

    static void on_offer_mime(void* data, wl_data_offer* offer, const char* mime) {
        WaylandWindow* w = self(data);
        auto it = w->m_offers.find(offer);
        if (it == w->m_offers.end() || !mime) return;
        try { it->second.emplace_back(mime); } catch (...) {}
    }

    static void on_offer_source_actions(void*, wl_data_offer*, std::uint32_t) {}
    static void on_offer_action(void*, wl_data_offer*, std::uint32_t) {}

    static void on_dd_data_offer(void* data, wl_data_device*, wl_data_offer* offer) {
        WaylandWindow* w = self(data);
        if (!offer) return;
        try { w->m_offers[offer]; } catch (...) { wl_data_offer_destroy(offer); return; }
        static const wl_data_offer_listener ol = { &WaylandWindow::on_offer_mime, &WaylandWindow::on_offer_source_actions, &WaylandWindow::on_offer_action };
        wl_data_offer_add_listener(offer, &ol, w);
    }

    static void on_dd_enter(void* data, wl_data_device*, std::uint32_t serial, wl_surface* surface, wl_fixed_t x, wl_fixed_t y, wl_data_offer* offer) {
        WaylandWindow* w = self(data);
        if (w->m_dnd_offer && w->m_dnd_offer != offer && w->m_dnd_offer != w->m_selection_offer) w->forget_offer(w->m_dnd_offer);
        w->m_dnd_offer = offer;
        w->m_dnd_serial = serial;
        w->m_dnd_x = wl_fixed_to_double(x) * w->m_scale;
        w->m_dnd_y = wl_fixed_to_double(y) * w->m_scale;
        w->m_dnd_accept = offer && surface == w->m_surface && w->m_drop_enabled && w->offer_has(offer, "text/uri-list");

        if (offer) {
            wl_data_offer_accept(offer, serial, w->m_dnd_accept ? "text/uri-list" : nullptr);
            if (wl_data_offer_get_version(offer) >= 3) {
                if (w->m_dnd_accept) wl_data_offer_set_actions(offer, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY | WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);
                else wl_data_offer_set_actions(offer, WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE, WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE);
            }
        }

        if (surface != w->m_surface || !w->m_drop_enabled) return;
        w->m_dnd_inside = true;
        WindowEvent e;
        e.type = WindowEventType::DragEnter;
        e.x = clamp_coord(w->m_dnd_x);
        e.y = clamp_coord(w->m_dnd_y);
        e.fx = static_cast<float>(w->m_dnd_x);
        e.fy = static_cast<float>(w->m_dnd_y);
        w->dispatch(e);
    }

    static void on_dd_leave(void* data, wl_data_device*) {
        WaylandWindow* w = self(data);
        if (w->m_dnd_offer && w->m_dnd_offer != w->m_selection_offer) w->forget_offer(w->m_dnd_offer);
        w->m_dnd_offer = nullptr;
        w->m_dnd_accept = false;
        if (!w->m_dnd_inside) return;
        w->m_dnd_inside = false;
        WindowEvent e;
        e.type = WindowEventType::DragLeave;
        w->dispatch(e);
    }

    static void on_dd_motion(void* data, wl_data_device*, std::uint32_t, wl_fixed_t x, wl_fixed_t y) {
        WaylandWindow* w = self(data);
        w->m_dnd_x = wl_fixed_to_double(x) * w->m_scale;
        w->m_dnd_y = wl_fixed_to_double(y) * w->m_scale;
        if (!w->m_dnd_inside) return;
        WindowEvent e;
        e.type = WindowEventType::DragOver;
        e.x = clamp_coord(w->m_dnd_x);
        e.y = clamp_coord(w->m_dnd_y);
        e.fx = static_cast<float>(w->m_dnd_x);
        e.fy = static_cast<float>(w->m_dnd_y);
        w->dispatch(e);
    }

    static void on_dd_drop(void* data, wl_data_device*) {
        WaylandWindow* w = self(data);
        wl_data_offer* offer = w->m_dnd_offer;
        if (!offer) return;
        std::string payload;
        bool ok = false;

        if (w->m_dnd_accept) {
            try { ok = w->receive_offer(offer, "text/uri-list", payload); } catch (...) { ok = false; }
            if (wl_data_offer_get_version(offer) >= 3) wl_data_offer_finish(offer);
        }

        if (offer != w->m_selection_offer) w->forget_offer(offer);
        w->m_dnd_offer = nullptr;
        w->m_dnd_accept = false;
        const bool inside = w->m_dnd_inside;
        w->m_dnd_inside = false;
        if (!ok || !inside) return;
        WindowEvent e;
        e.type = WindowEventType::FilesDropped;
        try { e.paths = parse_uri_list(payload); } catch (...) { return; }
        e.x = clamp_coord(w->m_dnd_x);
        e.y = clamp_coord(w->m_dnd_y);
        e.fx = static_cast<float>(w->m_dnd_x);
        e.fy = static_cast<float>(w->m_dnd_y);
        if (!e.paths.empty()) w->dispatch(e);
    }

    static void on_dd_selection(void* data, wl_data_device*, wl_data_offer* offer) {
        WaylandWindow* w = self(data);
        if (w->m_selection_offer && w->m_selection_offer != offer && w->m_selection_offer != w->m_dnd_offer) w->forget_offer(w->m_selection_offer);
        w->m_selection_offer = offer;
        if (w->m_source) w->m_own_clipboard = offer && !w->m_clip_marker.empty() && w->offer_has(offer, w->m_clip_marker.c_str());
        else w->m_own_clipboard = false;
    }

    static void on_source_target(void*, wl_data_source*, const char*) {}

    static void on_source_send(void* data, wl_data_source*, const char*, std::int32_t fd) {
        WaylandWindow* w = self(data);
        write_all(fd, w->m_clipboard);
        ::close(fd);
    }

    static void on_source_cancelled(void* data, wl_data_source* source) {
        WaylandWindow* w = self(data);
        if (source == w->m_source) {
            w->m_source = nullptr;
            w->m_own_clipboard = false;
        }
        wl_data_source_destroy(source);
    }

    static void on_source_dnd_performed(void*, wl_data_source*) {}
    static void on_source_dnd_finished(void*, wl_data_source*) {}
    static void on_source_action(void*, wl_data_source*, std::uint32_t) {}

    static void on_ti_enter(void* data, zwp_text_input_v3*, wl_surface* surface) {
        WaylandWindow* w = self(data);
        w->m_ti_focused = surface == w->m_surface;
        w->update_text_input();
    }

    static void on_ti_leave(void* data, zwp_text_input_v3*, wl_surface*) {
        WaylandWindow* w = self(data);
        w->m_ti_focused = false;
        w->update_text_input();
    }

    static void on_ti_preedit(void* data, zwp_text_input_v3*, const char* text, std::int32_t begin, std::int32_t) {
        WaylandWindow* w = self(data);
        try {
            w->m_ti_pending_preedit = text ? text : "";
            w->m_ti_pending_cursor = begin < 0 ? -1 : utf8_codepoints_before(w->m_ti_pending_preedit, static_cast<std::size_t>(begin));
            w->m_ti_has_preedit = true;
        } catch (...) {}
    }

    static void on_ti_commit(void* data, zwp_text_input_v3*, const char* text) {
        WaylandWindow* w = self(data);
        try {
            w->m_ti_pending_commit = text ? text : "";
            w->m_ti_has_commit = true;
        } catch (...) {}
    }

    static void on_ti_delete(void*, zwp_text_input_v3*, std::uint32_t, std::uint32_t) {}

    static void on_ti_done(void* data, zwp_text_input_v3*, std::uint32_t) {
        WaylandWindow* w = self(data);
        const bool had_preedit = !w->m_preedit.empty();

        if (w->m_ti_has_commit && !w->m_ti_pending_commit.empty() && w->m_text_active) {
            WindowEvent t;
            t.type = WindowEventType::TextInput;
            t.text = w->m_ti_pending_commit;
            w->dispatch(t);
        }

        std::string preedit;
        int cursor = -1;
        if (w->m_ti_has_preedit) { preedit = w->m_ti_pending_preedit; cursor = w->m_ti_pending_cursor; }

        if (had_preedit || !preedit.empty()) {
            w->m_preedit = preedit;
            WindowEvent e;
            e.type = WindowEventType::TextEditing;
            e.text = preedit;
            e.text_cursor = cursor < 0 ? utf8_codepoints_before(preedit, preedit.size()) : cursor;
            w->dispatch(e);
        }

        w->m_ti_has_commit = false;
        w->m_ti_has_preedit = false;
        w->m_ti_pending_commit.clear();
        w->m_ti_pending_preedit.clear();
        w->m_ti_pending_cursor = -1;
    }
};

struct MonitorProbe {
    wl_registry*            registry = nullptr;
    zxdg_output_manager_v1* xdg_mgr  = nullptr;
    std::vector<std::unique_ptr<OutputInfo>> outputs;
    bool has_compositor = false, has_shm = false, has_wm_base = false;

    static void on_geometry(void* data, wl_output*, std::int32_t x, std::int32_t y, std::int32_t mw, std::int32_t mh, std::int32_t, const char*, const char*, std::int32_t) {
        OutputInfo* o = static_cast<OutputInfo*>(data);
        if (!o->has_logical_pos) { o->x = x; o->y = y; }
        o->mm_w = mw;
        o->mm_h = mh;
    }

    static void on_mode(void* data, wl_output*, std::uint32_t flags, std::int32_t w, std::int32_t h, std::int32_t refresh) {
        if (!(flags & WL_OUTPUT_MODE_CURRENT)) return;
        OutputInfo* o = static_cast<OutputInfo*>(data);
        o->mode_w = w;
        o->mode_h = h;
        o->refresh_mhz = refresh;
    }

    static void on_done(void*, wl_output*) {}
    static void on_scale(void* data, wl_output*, std::int32_t f) { static_cast<OutputInfo*>(data)->scale = std::max(1, f); }
    static void on_name(void* data, wl_output*, const char* n) { try { static_cast<OutputInfo*>(data)->connector = n ? n : ""; } catch (...) {} }
    static void on_description(void* data, wl_output*, const char* d) { try { static_cast<OutputInfo*>(data)->description = d ? d : ""; } catch (...) {} }

    static void on_xdg_position(void* data, zxdg_output_v1*, std::int32_t x, std::int32_t y) {
        OutputInfo* o = static_cast<OutputInfo*>(data);
        o->x = x;
        o->y = y;
        o->has_logical_pos = true;
    }

    static void on_xdg_size(void* data, zxdg_output_v1*, std::int32_t w, std::int32_t h) {
        OutputInfo* o = static_cast<OutputInfo*>(data);
        o->logical_w = w;
        o->logical_h = h;
    }

    static void on_xdg_done(void*, zxdg_output_v1*) {}
    static void on_xdg_name(void* data, zxdg_output_v1*, const char* n) { OutputInfo* o = static_cast<OutputInfo*>(data); try { if (o->connector.empty() && n) o->connector = n; } catch (...) {} }
    static void on_xdg_description(void* data, zxdg_output_v1*, const char* d) { OutputInfo* o = static_cast<OutputInfo*>(data); try { if (o->description.empty() && d) o->description = d; } catch (...) {} }

    static void on_global(void* data, wl_registry* reg, std::uint32_t name, const char* iface, std::uint32_t version) {
        MonitorProbe* p = static_cast<MonitorProbe*>(data);

        try {
            if (std::strcmp(iface, wl_compositor_interface.name) == 0) p->has_compositor = true;
            else if (std::strcmp(iface, wl_shm_interface.name) == 0) p->has_shm = true;
            else if (std::strcmp(iface, xdg_wm_base_interface.name) == 0) p->has_wm_base = true;
            else if (std::strcmp(iface, zxdg_output_manager_v1_interface.name) == 0 && !p->xdg_mgr) {
                p->xdg_mgr = static_cast<zxdg_output_manager_v1*>(wl_registry_bind(reg, name, &zxdg_output_manager_v1_interface, std::min<std::uint32_t>(version, 3)));
            } else if (std::strcmp(iface, wl_output_interface.name) == 0) {
                std::unique_ptr<OutputInfo> o(new OutputInfo());
                o->name = name;
                o->output = static_cast<wl_output*>(wl_registry_bind(reg, name, &wl_output_interface, std::min<std::uint32_t>(version, 4)));
                if (!o->output) return;
                static const wl_output_listener ol = { &MonitorProbe::on_geometry, &MonitorProbe::on_mode, &MonitorProbe::on_done, &MonitorProbe::on_scale, &MonitorProbe::on_name, &MonitorProbe::on_description };
                wl_output_add_listener(o->output, &ol, o.get());
                p->outputs.push_back(std::move(o));
            }
        } catch (...) {}
    }

    static void on_global_remove(void*, wl_registry*, std::uint32_t) {}

    bool run(wl_display* d, bool want_outputs) {
        registry = wl_display_get_registry(d);
        if (!registry) return false;
        static const wl_registry_listener rl = { &MonitorProbe::on_global, &MonitorProbe::on_global_remove };
        wl_registry_add_listener(registry, &rl, this);
        if (wl_display_roundtrip(d) < 0) return false;
        if (!want_outputs) return true;

        if (xdg_mgr) {
            static const zxdg_output_v1_listener xl = { &MonitorProbe::on_xdg_position, &MonitorProbe::on_xdg_size, &MonitorProbe::on_xdg_done, &MonitorProbe::on_xdg_name, &MonitorProbe::on_xdg_description };
            for (auto& o : outputs) {
                o->xdg = zxdg_output_manager_v1_get_xdg_output(xdg_mgr, o->output);
                if (o->xdg) zxdg_output_v1_add_listener(o->xdg, &xl, o.get());
            }
        }

        return wl_display_roundtrip(d) >= 0;
    }

    void destroy() noexcept {
        for (auto& o : outputs) {
            if (o->xdg) zxdg_output_v1_destroy(o->xdg);
            if (o->output) {
                if (wl_output_get_version(o->output) >= 3) wl_output_release(o->output);
                else wl_output_destroy(o->output);
            }
        }
        outputs.clear();
        if (xdg_mgr) { zxdg_output_manager_v1_destroy(xdg_mgr); xdg_mgr = nullptr; }
        if (registry) { wl_registry_destroy(registry); registry = nullptr; }
    }
};

} // namespace

std::unique_ptr<ImplBase> make_wayland_window_impl(IWindowEventHandler* handler, const colors::Color& background) {
    std::unique_ptr<WaylandWindow> w(new WaylandWindow(handler, background));
    if (!w->connect()) return nullptr;
    return w;
}

bool wayland_probe() noexcept {
    if (!wayland::client().ok || !wayland::xkb().ok) return false;
    wl_display* d = wl_display_connect(nullptr);
    if (!d) return false;
    bool ok = false;

    try {
        MonitorProbe p;
        ok = p.run(d, false) && p.has_compositor && p.has_shm && p.has_wm_base;
        p.destroy();
    } catch (...) {
        ok = false;
    }

    wl_display_disconnect(d);
    return ok;
}

std::vector<MonitorInfo> wayland_monitors() {
    std::vector<MonitorInfo> out;
    if (!wayland::client().ok) return out;
    wl_display* d = wl_display_connect(nullptr);
    if (!d) return out;
    MonitorProbe p;

    try {
        if (p.run(d, true)) {
            for (std::size_t i = 0; i < p.outputs.size(); ++i) {
                const OutputInfo& o = *p.outputs[i];
                MonitorInfo m;
                m.name = !o.description.empty() ? o.description : o.connector;
                if (m.name.empty()) m.name = "Wayland output " + std::to_string(i);
                const int lw = o.logical_w > 0 ? o.logical_w : (o.mode_w > 0 ? o.mode_w / std::max(1, o.scale) : 0);
                const int lh = o.logical_h > 0 ? o.logical_h : (o.mode_h > 0 ? o.mode_h / std::max(1, o.scale) : 0);
                m.bounds = Rect{ o.x, o.y, static_cast<unsigned int>(std::max(0, o.mode_w)), static_cast<unsigned int>(std::max(0, o.mode_h)) };
                m.work_area = m.bounds;
                m.current.width = static_cast<unsigned int>(std::max(0, o.mode_w));
                m.current.height = static_cast<unsigned int>(std::max(0, o.mode_h));
                m.current.refresh_rate = o.refresh_mhz / 1000.0;
                m.modes.push_back(m.current);
                m.scale = lw > 0 && o.mode_w > 0 ? static_cast<float>(o.mode_w) / static_cast<float>(lw) : static_cast<float>(o.scale);
                if (lh > 0 && o.mode_h > 0 && lw <= 0) m.scale = static_cast<float>(o.mode_h) / static_cast<float>(lh);
                m.dpi = 96.0f * m.scale;
                m.physical_width_mm = static_cast<unsigned int>(std::max(0, o.mm_w));
                m.physical_height_mm = static_cast<unsigned int>(std::max(0, o.mm_h));
                m.primary = i == 0;
                m.handle = o.name;
                out.push_back(std::move(m));
            }
        }
    } catch (...) {}

    p.destroy();
    wl_display_disconnect(d);
    return out;
}

} // namespace detail
} // namespace windows
} // namespace fizmo

#endif // OS_LINUX && FIZMO_HAS_WAYLAND
