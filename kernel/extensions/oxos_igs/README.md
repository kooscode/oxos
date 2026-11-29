# oxos_igs: in-game shortcuts

Buttons held together in any title (XDK or nxdk) reset the console or start an XBE. LT + RT + BACK + BLACK goes back to the dashboard.
Design: [`spec/oxos_internal/48_in_game_shortcuts.md`](../../../spec/oxos_internal/48_in_game_shortcuts.md).

## Install
| File | On the console |
|---|---|
| `oxos_igs.xos` (`make -C kernel extensions`: `build/kernel/extensions/oxos_igs/`) | `C:\OXOS\extensions\oxos_igs.xos` |
| `oxos_igs.ini` (this folder) | `C:\OXOS\extensions\oxos_igs.ini` |

In `C:\OXOS\oxos_extensions.ini` (the release ships it on):
```ini
[oxos_igs]
extension = oxos_igs.xos
enabled = yes
```

## Shortcuts
One `[section]` per shortcut in `oxos_igs.ini` (the file explains each key). As shipped:

| Shortcut | Buttons | Does |
|---|---|---|
| `[dashboard]` | LT + RT + BACK + BLACK | powers the console off and on (`action = coldboot`) |
| `[ftp]` (commented out) | BLACK + WHITE | starts the FTP server (`action = direct`, `target = C:\OXOS\apps\xodk_dash.xbe`) |

- `action`: `coldboot`, `warmboot` (a reset), `direct` (the `target`, or the dashboard without one, by a quick reboot).
- `toast_message` shows first, for `toast_timeout` seconds (default 2); the action follows `launch_delay` seconds later (0–5, default 1; 0: at once, no
  message).
- A shortcut fires once, when exactly its buttons are held; release them to use it again. Buttons held as a title starts do not fire it.
- A `direct` shortcut whose target already runs does nothing.
- A broken section is skipped and logged (`logging_enabled = yes`: `C:\OXOS\log\extensions.log`).
- Without the extension (safe boot, or off), LT + RT + BACK + BLACK held 3 s still powers the console off and on.
