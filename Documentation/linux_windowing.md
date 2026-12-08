# Linux windowing: Wayland and X11

On Linux, `fizmo::windows::Window` has two backends: a native Wayland one and the X11 one. Every program that uses fizmo windows (Walnut, Grove, Canopy and the rest) gets the right one without code changes.

## Which backend is used

The choice is made once per process, when the first window is made:

1. `set_linux_backend(...)`, if the program called it before making a window.
2. The `FIZMO_LINUX_BACKEND` environment variable: `wayland`, `x11` or `auto`.
3. Otherwise `auto`: Wayland when the session is a Wayland session (`WAYLAND_DISPLAY` is set or `XDG_SESSION_TYPE=wayland`) and a compositor answers, X11 when `DISPLAY` is set, and Wayland as the last try.

If the Wayland connection fails, the window falls back to X11 (through Xwayland in a Wayland session).

```cpp
using namespace fizmo::windows;

set_linux_backend(LinuxBackend::X11);   // before the first Window, to force X11
LinuxBackend b = linux_backend();       // what is in use
bool built = wayland_supported();       // this fizmo was built with Wayland
bool ready = wayland_available();       // a compositor answered
```

```sh
FIZMO_LINUX_BACKEND=x11 ./canopy       # force X11 for one run
```

## Building

The Wayland backend is built when CMake finds `wayland-scanner`, the Wayland client headers and the xkbcommon headers:

| Distro | Packages |
|---|---|
| Fedora | `wayland-devel libxkbcommon-devel` |
| Debian / Ubuntu | `libwayland-dev libxkbcommon-dev` |
| Arch | `wayland libxkbcommon` |

The protocol XML files are in `Source/Windows/Windows Impl/Wayland/protocols`, so no `wayland-protocols` package is needed, and the code is generated into the build folder with `wayland-scanner`. `-DFIZMO_WAYLAND=OFF` builds X11 only.

Nothing extra is linked: `libwayland-client`, `libwayland-cursor`, `libwayland-egl`, `libxkbcommon` and `libEGL` are opened at run time, the same way fizmo already opens Vulkan, XInput2 and Xcursor. A binary built with Wayland still runs on a machine without those libraries and uses X11 there.

## What the Wayland backend does

| Feature | How |
|---|---|
| Windows | `xdg-shell` toplevels |
| Title bar | server-side decorations through `xdg-decoration` (KDE, wlroots); fizmo draws its own title bar with close, maximize and minimize buttons and resize edges where the compositor has none (GNOME, Weston) |
| HiDPI | `fractional-scale-v1` with `viewporter`, so 125% and 150% are sharp; otherwise the integer scale of the output. Sizes and mouse positions are in pixels, like X11 and Windows, and `dpi_scale()` gives the scale |
| Vulkan | `VK_KHR_wayland_surface` (the instance turns on both the Xlib and the Wayland surface extensions when the driver has them) |
| OpenGL | EGL on a `wl_egl_window` |
| Software renderer | the CPU renderer presenting through `wl_shm` buffers |
| Keyboard | xkbcommon keymaps from the compositor, compose and dead keys, key repeat from the compositor's settings, physical and logical keys |
| Text input / IME | `text-input-v3` (preedit gives `TextEditing`, commits give `TextInput`) |
| Mouse | buttons, double clicks, high resolution wheels (`axis_value120`) and touchpad scrolling |
| Mouse lock | `pointer-constraints` and `relative-pointer` (raw, unaccelerated motion, like XInput2 raw motion on X11) |
| Cursors | `cursor-shape-v1`, otherwise the Xcursor theme from `XCURSOR_THEME` and `XCURSOR_SIZE`; custom cursor images |
| Clipboard | `wl_data_device` selection, text |
| Drag and drop | `text/uri-list` drops from file managers such as Dolphin, as `FilesDropped` |
| Focus | `xdg-activation`, including the token a launcher passes in `XDG_ACTIVATION_TOKEN` |
| Window icon | `xdg-toplevel-icon` (square images only); `set_app_id` also lets the desktop match the window to its `.desktop` file |
| Monitors | `wl_output` with `xdg-output` for positions and logical sizes |
| Touch | `wl_touch`, with the same mouse emulation as X11 |

## Differences from X11

Wayland leaves some things to the compositor on purpose:

- `position()` and `set_position()` return `false`: a window can't read or choose where it is on screen, and `WindowMove` never fires.
- `focus()` asks the compositor to raise the window; it may only flash it in the taskbar instead.
- `minimize()` works, but there is no way to read whether a window is minimized; `WindowMinimize` comes from the compositor's `suspended` state when it sends one.
- `Borderless` and `Fullscreen` are both compositor fullscreen; Wayland never changes the display mode.
- Global hotkeys and screen capture are not part of the window: they go through the `GlobalShortcuts` and `ScreenCast` portals.
