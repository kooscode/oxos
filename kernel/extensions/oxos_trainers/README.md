# oxos_trainers: Universal Trainers

Runs a game's trainer from any dashboard, disc image or disc. Before a game that has a trainer, a menu shows the trainer and its cheats; A starts the game.
Design: [`spec/oxos_internal/37_universal_trainers.md`](../../../spec/oxos_internal/37_universal_trainers.md).

## Install
| File | On the console |
|---|---|
| `oxos_trainers.xos` (`make -C kernel extensions`: `build/kernel/extensions/oxos_trainers/`) | `C:\OXOS\extensions\oxos_trainers.xos` |
| `oxos_trainers.xbe`, the menu (from `app/`) | `C:\OXOS\extensions\oxos_trainers.xbe` |
| `oxos_trainers.ini` (generated from the trainer pack) | `C:\OXOS\extensions\oxos_trainers.ini` |
| the trainers (`third_party/xbox_trainers/trainers/*.etm`) | `C:\OXOS\trainers\` |

In `C:\OXOS\oxos_extensions.ini` (the release ships `enabled = no`):
```ini
[oxos_trainers]
extension = oxos_trainers.xos
enabled = yes
```

## Use it
1. Start a game from a dashboard, a launcher or the File Manager: the menu comes first.
2. Switch the trainer and the cheats you want on (D-pad, A), then Start Game. The menu saves them in `oxos_trainers.ini`.
3. If a trainer does nothing or the game crashes, turn it off (or try that game's trainer in the pack's `variants/`): a trainer fits one version of a game.

**Adding and removing trainers:** copy `.etm` files into `C:\OXOS\trainers\`, or delete them. The menu updates `oxos_trainers.ini` each time it starts;
start `oxos_trainers.xbe` on its own to see how many it added and removed.

## oxos_trainers.ini
A section per title the pack has a trainer for, named by title ID, every trainer off:
```ini
; Halo 2: Halo 2 (NTSC/PAL) +13, Trainer By acidflash & dootdoo - Evox-T
[4D530064]
title = Halo 2
trainer = Halo 2.etm
trainer_enabled = yes
1. Infinite Ammo = yes
2. Rapid Fire = no
...
10. Never Die = yes
```
- `trainer_enabled = yes` runs the trainer; each cheat is `N. name = yes` or `no`. N is the cheat's number in the trainer; the name is only for you.
- With `logging_enabled = yes` under `[oxos_trainers]`: `C:\OXOS\log\extensions.log` says what happened
  (`[oxos_trainers] Halo 2: trainer Halo 2.etm applied, 2 of 13 cheats on.`), and the menu writes `oxos_trainers_scan.log`.

## Good to know
- **XBMC4Gamers:** a game started there with its own trainer installed gets that trainer, not this one.
- **nxdk programs** (ISO launchers, homebrew) never get the menu; the game a launcher starts does.
- **A disc the console starts by itself** (in the drive at power-on, or xemu's "Load Disc", unless `launch_dvd_at_boot = no` under `[compatibility]`
  in `C:\OXOS\oxos_settings.ini`) gets the menu too.
- Trainers that need a dashboard's helper routines (none in the pack) are not run.
- How it loads and calls a trainer: spec oxos/37 and [oxos/23 §1](../../../spec/oxos_internal/23_trainer_hook.md).
