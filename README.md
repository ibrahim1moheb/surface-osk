# Surface OSK

A lightweight, semi-transparent **on-screen keyboard with an embedded multi-touch touchpad** built right over the middle keys — designed for **Microsoft Surface**, 2-in-1s, and detachable-screen tablets on **Linux (Wayland)** and **Windows 10/11**.

![Surface OSK Preview](assets/preview.png)

## Why This Exists

When you detach the physical keyboard on a tablet or 2-in-1, standard on-screen keyboards leave you without a trackpad, multi-touch gestures, or a fast way to reach small UI targets. **Surface OSK** matches the compact **Surface Type Cover (US ANSI)** layout while turning the center keys (`4–0`, `E–P`, `D–L`, `C–,`) into an active touchpad:

- **Tap** a middle key → types the key normally.
- **Slide 1 finger** across the middle keys → moves the mouse pointer smoothly.
- **Use 2, 3, or 4 fingers** → scrolls, right-clicks, zooms, switches columns/workspaces, or opens Overview.

### Tested & Targeted Devices
Works on detachable-screen tablets and 2-in-1 laptops including **Microsoft Surface Pro (4–11)**, **Surface Go**, **Lenovo ThinkPad X1 Tablet**, **Dell Latitude Detachable**, **HP Spectre x2**, **ASUS ROG Flow Z13**, and **StarLite**.

## Platform Support

| Feature | Linux (Wayland) | Windows 10 / 11 |
|---|---|---|
| Focus-safe semi-transparent overlay | `gtk4-layer-shell` (`OVERLAY`, `NONE`) | Win32 `WS_EX_NOACTIVATE \| WS_EX_LAYERED` |
| Mouse pass-through ghost mode | Auto-fades to `~8%` & passes clicks underneath when mouse enters | — |
| Tap middle keys / slide for mouse | True `/dev/uinput` Precision Touchpad | Native `WM_POINTER` + `SendInput` |
| Click/drag while moving pointer | 2nd finger tap/hold emits `BTN_LEFT` during 1-finger move | — |
| Mode selector | Flat segmented bar (`Auto` \| `Pad` \| `Keys`) | Single toggle button |
| 2-finger scroll & right-click | Native `libinput` (`natural-scroll`, pinch zoom) | Built-in wheel/hwheel + right-click |
| 3-finger horizontal swipe | 1:1 `niri` column scrolling (axis-locked) | Virtual desktop switch (`Win+Ctrl+←/→`) |
| 3-finger vertical swipe | 1:1 `niri` workspace switching | Task View (`Win+Tab`) / Desktop (`Win+D`) |
| 4-finger swipe | 1:1 `niri` Overview open/close | — |
| Toggle keyboard | Top bar button (DMS/Waybar), `Mod+Alt+K`, **4-finger screen tap (`4T` ON by default)** | **Floating `⌨` pill**, System Tray, `Win+Alt+K`, 4-finger tap on keyboard |
| Dynamic theme & opacity slider | Dynamic DMS theme sync + `20–98%` slider | Dark Surface glass (`78%` layered alpha) |
| Dual EN / AR key legends | Auto-detected from `niri` (`us,ara`) | Auto-detected from Windows keyboard layouts |
| Resize presets (`S` / `M` / `L`) | `268px` / `348px` / `430px` | `268px` / `348px` / `430px` |

---

## Linux Installation (Wayland: niri, Hyprland, Sway)

### Dependencies

**Fedora:**
```bash
sudo dnf install gcc make pkgconf-pkg-config gtk4-devel gtk4-layer-shell-devel cairo-devel pango-devel glib2-devel
```

**Arch Linux:**
```bash
sudo pacman -S gcc make pkgconf gtk4 gtk4-layer-shell cairo pango glib2
```

**Debian / Ubuntu:**
```bash
sudo apt install build-essential pkg-config libgtk-4-dev libgtk4-layer-shell-dev libcairo2-dev libpango1.0-dev libglib2.0-dev
```

### Build & Install

```bash
git clone https://github.com/ibrahim1moheb/surface-osk.git
cd surface-osk
chmod +x install.sh
./install.sh
```

Or install manually:
```bash
make
make install          # ~/.local/bin/surface-osk
make install-desktop  # ~/.local/share/applications/surface-osk.desktop
make install-dms      # optional: DankMaterialShell bar + Control Center + Settings plugin
```

### Enable 4-Finger Screen Tap Toggle (Linux)

```bash
sudo usermod -aG input "$USER"
```
Log out and log back in for group membership to take effect.

### Compositor & Bar Integrations

- **DankMaterialShell (DMS):** installed automatically by `./install.sh` (includes top bar button, Control Center tile, and Settings page for 4-finger tap, mode, size, opacity, sensitivity, and secondary legends).
- **Waybar:** ready-to-paste custom module in [`contrib/waybar.jsonc`](contrib/waybar.jsonc).
- **niri / Hyprland / Sway keybinds:** see [`contrib/compositors.md`](contrib/compositors.md).

### CLI & IPC Commands (Linux)

```bash
surface-osk toggle                 # Toggle visibility (starts daemon automatically)
surface-osk show | hide | status   # Control or query visibility
surface-osk watch                  # Stream visible/hidden state changes (for bar widgets)
surface-osk config                 # Print active configuration and touchscreen status
surface-osk size:s|m|l             # Set keyboard height preset
surface-osk mode:auto|pad|keys     # Set center touchpad mode
surface-osk 4tap:on|off|toggle     # Toggle 4-finger touchscreen activation
surface-osk ghost:on|off|toggle    # Toggle mouse pass-through ghost mode
surface-osk opacity:46             # Set panel opacity (20-98)
surface-osk sens:1.9               # Set pointer sensitivity (0.8-5.0)
surface-osk secondary:auto|ara|off # Control secondary Arabic keycap legends
surface-osk quit                   # Stop the daemon cleanly
```

Configuration is stored in `~/.config/surface-osk/config`.

---

## Windows 10 / 11 (Native Win32 Port)

The Windows version is a zero-dependency standalone executable (`surface-osk.exe`) in [`windows/`](windows/surface-osk.c) that uses pure Win32 (`WM_POINTER` multi-touch, `SendInput`, `WS_EX_NOACTIVATE | WS_EX_LAYERED`).

### Download Pre-built Binary
Download `surface-osk.exe` (and the Linux binary) from the repository's **Actions** artifacts or **Releases** page (built automatically on every push by GitHub Actions).

### Or Build From Source

**MinGW-w64 / MSYS2:**
```bash
cd windows
make
```

**Or direct command:**
```bash
gcc -O2 -Wall -Wextra -std=gnu11 -mwindows -municode windows/surface-osk.c -o surface-osk.exe -luser32 -lgdi32 -lshell32 -ldwmapi -lm
```

Run `surface-osk.exe`:
- Tap the **floating `⌨` button** (bottom-right) or **System Tray icon** to show/hide.
- Press **`Win + Alt + K`** anywhere to toggle.
- Right-click the tray icon to switch touchpad mode (`Auto` / `Pad Only` / `Keys Only`), height (`S` / `M` / `L`), or hide the floating button.

> **Note:** On Windows, the standalone executable was built and verified via GitHub Actions `windows-latest` CI; if you hit any driver-specific touch quirk on your tablet, please open an issue with your device model!

---

## Troubleshooting (Linux)

- **Keyboard opens but does not type or move pointer:** verify `/dev/uinput` is writable (`ls -l /dev/uinput`). If needed, add a udev rule:
  ```udev
  KERNEL=="uinput", MODE="0660", GROUP="input", OPTIONS+="static_node=uinput"
  ```
- **4-finger tap does not trigger:** check `surface-osk config` — confirm `4tap=1` and `ts_active=1`. If `ts_active=0`, ensure your user is in the `input` group.
- **Duplicate gestures with `lisgd`:** disable `lisgd` 3/4-finger bindings if you use `surface-osk`'s native multi-touch touchpad gestures.

## Contributing

Contributions for additional keyboard layouts (ISO, Colemak, French AZERTY, German QWERTZ, etc.), packaging (AUR / COPR / winget), or Windows/Linux tablet refinements are very welcome!

## License

[MIT](LICENSE)
