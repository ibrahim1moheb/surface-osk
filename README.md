# Surface OSK

A lightweight, semi-transparent **Wayland on-screen keyboard** with an **embedded multi-touch Precision Touchpad** built right over the middle keys — designed for **Microsoft Surface**, 2-in-1s, and detachable-screen Linux tablets running `wlr-layer-shell` compositors such as **niri**, Sway, or Hyprland.

![Surface OSK Preview](assets/preview.png)

## Why This Exists

When you detach the physical keyboard on a Surface Pro or Linux tablet, standard on-screen keyboards leave you without a trackpad, multi-touch gestures, or a fast way to reach small UI targets. **Surface OSK** mimics a compact laptop keyboard (Surface Pro Type Cover US ANSI layout) while turning the center keys into a real Linux **Type-B multi-touch Precision Touchpad** (`ID_INPUT_TOUCHPAD=1`) via `/dev/uinput`:

- **Tap** a middle key → types the key normally.
- **Slide 1 finger** across the middle keys → moves the mouse pointer smoothly.
- **Use 2, 3, or 4 fingers** → triggers native `libinput` / compositor gestures directly (scrolling, pinch-to-zoom, column & workspace swipes, Overview).

## Features

- **Surface Type Cover US ANSI Layout** — `Esc`, dual-mode `F1`–`F12` (media/brightness/volume/navigation + `Fn` lock), `PrtSc`, `Del`/`Ins`, modifiers with tap-to-latch / double-tap-to-lock, `Space`, and half-height arrow keys.
- **True Virtual Precision Touchpad** — registers three clean `/dev/uinput` devices (`Surface Pro OSK Keyboard`, `Surface Pro OSK Touchpad`, and `Surface Pro OSK Buttons`), so your compositor applies its own touchpad rules (`natural-scroll`, `tap`, `accel-speed`, `scroll-factor`).
- **Effortless 3 & 4-Finger Swipes** — dedicated swipe gain with smart directional axis locking so sideways column swipes never wobble into vertical workspace switches, plus an edge join margin when extra fingers touch slightly outside the frame.
- **4-Finger Screen Tap Toggle** — tap anywhere on your touchscreen with **4 fingers** to show or hide the keyboard (auto-detects `IPTSD Virtual Touchscreen` or any direct multi-touch screen; toggleable via the header `4T` button, DMS Settings, or config).
- **Semi-Transparent Glass UI** — Cairo + Pango rendering with dynamic **DMS** theme accent sync and adjustable opacity (`20%`–`98%`).
- **Focus-Safe Layer Shell** — runs on `OVERLAY` with `keyboard-mode = NONE`, so tapping keys never steals focus from your active app.
- **Resizable Presets** — `S` (`268px`), `M` (`348px`), and `L` (`430px`) heights that dynamically grow and shrink via Wayland layer-shell.
- **Dual-Layout Aware** — syncs live with `niri` keyboard layouts (`us` / `ara`) and automatically hides secondary Arabic legends when only English is configured (override anytime with `secondary:auto|ara|off`).
- **DankMaterialShell (DMS) Plugin** — includes a top-bar toggle pill with live active indicator, Control Center tile, and an English settings page.
- **Tiny & Zero Idle CPU** — ~80 KB C binary using `0%` steady-state CPU when idle.

## Native Touchpad Gestures (with niri)

| Gesture | Action |
|---|---|
| 1-finger tap (`Auto` mode) | Type the key underneath |
| 1-finger tap (`Pad Only` mode) | Left click (via `libinput`) |
| 1-finger slide | Move mouse pointer |
| 2-finger tap | Right click |
| 2-finger slide | Smooth natural scrolling (vertical & horizontal) |
| 2-finger pinch | Native Wayland pinch-to-zoom / rotate |
| 3-finger tap | Middle click |
| 3-finger horizontal swipe | 1:1 horizontal column scrolling in `niri` |
| 3-finger vertical swipe | 1:1 workspace switching in `niri` |
| 4-finger vertical swipe | 1:1 Workspace Overview open/close in `niri` |
| 4-finger tap *anywhere on screen* | Show / hide the keyboard (optional) |

> **Header strip controls:** `L` (left click / hold-drag), `Drag` (drag lock), `M`, `R`, mode cycle (`Auto` / `Pad Only` / `Keys Only`), sensitivity (`−` / `+`), `4T` (4-finger tap toggle), layout switcher (`EN`/`AR`), height (`S`/`M`/`L`), and hide (`✕`).

## Requirements

- A Wayland compositor supporting `wlr-layer-shell` (tested on **niri 26.04** + **Surface Pro 7** on Fedora 45).
- Build dependencies: `gcc`, `make`, `pkg-config`, `gtk4`, `gtk4-layer-shell`, `cairo`, `pango`, `glib/gio`.
- Read/write access to `/dev/uinput` (enabled by default in many systemd/seat sessions; otherwise add a udev rule).
- For the optional **4-finger screen tap toggle**: read access to `/dev/input/event*` (add your user to the `input` group).

### Installing Dependencies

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

## Installation

```bash
git clone https://github.com/ibrahim1moheb/surface-osk.git
cd surface-osk
chmod +x install.sh
./install.sh
```

Or install manually with `make`:
```bash
make
make install       # installs to ~/.local/bin/surface-osk
make install-dms   # optional: installs DMS bar & Control Center plugin
```

### Enable the 4-Finger Screen Tap Toggle (if needed)

```bash
sudo usermod -aG input "$USER"
```
Log out and log back in for the group change to take effect.

### Optional Keybind (niri)

```kdl
binds {
    Mod+Alt+K hotkey-overlay-title="Toggle On-Screen Keyboard" {
        spawn "/home/YOUR_USER/.local/bin/surface-osk" "toggle";
    }
}
```

## CLI & IPC Commands

```bash
surface-osk toggle                 # Toggle visibility (starts daemon automatically)
surface-osk show | hide | status   # Control or query visibility
surface-osk watch                  # Stream visible/hidden state changes (used by bar widget)
surface-osk config                 # Print active configuration and touchscreen status
surface-osk size:s|m|l             # Set keyboard height preset
surface-osk mode:auto|pad|keys     # Set center touchpad mode
surface-osk 4tap:on|off|toggle     # Toggle 4-finger touchscreen activation
surface-osk opacity:46             # Set panel opacity (20-98)
surface-osk sens:1.9               # Set pointer sensitivity (0.8-5.0)
surface-osk secondary:auto|ara|off # Control secondary Arabic keycap legends
surface-osk quit                   # Stop the daemon cleanly
```

## Configuration File

Preferences are automatically saved to `~/.config/surface-osk/config`:

```ini
tp_mode=0            # 0=Auto, 1=Pad Only, 2=Keys Only
size_preset=1        # 0=S (268px), 1=M (348px), 2=L (430px)
tp_sens=1.90         # 0.80 - 5.00
opacity=0.46         # 0.20 - 0.98
four_finger_tap=1    # 1=Enabled, 0=Disabled
secondary_mode=-1    # -1=Auto-detect from compositor, 0=English only, 1=Always Arabic
```

## Troubleshooting

- **Keyboard opens but does not type or move pointer:** verify `/dev/uinput` is writable (`ls -l /dev/uinput`). On systems without logind ACLs, add a udev rule:
  ```udev
  KERNEL=="uinput", MODE="0660", GROUP="input", OPTIONS+="static_node=uinput"
  ```
- **4-finger tap does not trigger:** check `surface-osk config` — confirm `4tap=1` and `ts_active=1`. If `ts_active=0`, ensure your user is in the `input` group.
- **Duplicate gestures with `lisgd`:** disable `lisgd` 3/4-finger bindings if you use `surface-osk`'s native multi-touch touchpad gestures.

## License

[MIT](LICENSE)
