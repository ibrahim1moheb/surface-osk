# Compositor Integration Examples

Surface OSK works on any Wayland compositor that supports `wlr-layer-shell`.

## niri

Add to `~/.config/niri/config.kdl`:

```kdl
binds {
    Mod+Alt+K hotkey-overlay-title="Toggle On-Screen Keyboard" {
        spawn "surface-osk" "toggle";
    }
}
```

## Hyprland

Add to `~/.config/hypr/hyprland.conf`:

```ini
bind = SUPER ALT, K, exec, surface-osk toggle
```

Optional transparency/no-blur rules:
```ini
layerrule = noanim, surface-osk
```

## Sway

Add to `~/.config/sway/config`:

```ini
bindsym $mod+Mod1+k exec surface-osk toggle
```

## Waybar

See [`contrib/waybar.jsonc`](waybar.jsonc) for a ready-to-paste top-bar toggle button that stays synced with `surface-osk watch`.

## DankMaterialShell (DMS)

Run `make install-dms` (or `./install.sh`) and enable **Surface OSK** in DMS Settings. It provides:
- A top-bar toggle pill with live active indicator
- A Control Center tile
- An English settings panel (4-finger screen tap toggle, touchpad mode, height, opacity, sensitivity, secondary legends)
