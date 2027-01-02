# 48. In-game shortcuts (IGS): an extension

Status: **implemented 2026-11-23**. OXOS's own design. Code: `kernel/extensions/oxos_igs/` (`oxos_igs.cpp`, the ini's reading and the firing rule in
`shortcuts.h`, the shipped `oxos_igs.ini`); the kernel's side is spec 22 §9 (`kernel/src/hardware/usb/pad_reports.cpp`) and spec 34 §7.3. Tests:
`tests/unit/test_in_game_shortcuts.cpp`, `test_toasts.cpp`. It replaces the in-game reset (spec/oxos_internal/22, IGR): the user, 2026-11-23: "lets
call IGR IGS (In Game Shortcuts)", an extension `oxos_igs.xos` configured in `oxos_igs.ini` like the trainers' extension, the default buttons as the in-game
reset's, a shortcut for the FTP server on BLACK + WHITE (commented out), and actions for a cold boot, a warm boot and a direct launch. The screenshot action
(§3.5) came on 2026-12-07 (user: "add the screenshot feature for IGS"): `screenshot.cpp`, the picture and the PNG in `shared/screen_capture/`
(`tests/unit/test_screen_capture.cpp`), the kernel's `oxos_title_pause` (export 416, spec 34 §9.1).

User, 2026-11-23: "IGR becomes IGS instead"; the shortcuts are an extension with an ini file like the trainers', the default buttons as today's in-game
reset, a commented-out shortcut for the FTP server on BLACK + WHITE, and actions for a cold boot, a warm boot and a direct launch.

## 1. What it is
- `C:\OXOS\extensions\oxos_igs.xos`, listed and enabled in the shipped `oxos_extensions.ini` (spec 34 §3.1), so it runs over every title, dashboards
  included. Its settings are `C:\OXOS\extensions\oxos_igs.ini`, next to it (spec 34 §10's names).
- It gets the pads' state from the kernel (spec 22 §9, through spec 34's pad events), so it covers every title however it was built.
- A shortcut is a set of buttons held together and an action. A shortcut fires when exactly its buttons are held, no others (user, 2026-11-23: "we only
  match EXACT buttons"), once: its buttons must all be released before it, or any other, can fire again.

## 2. `oxos_igs.ini`
```ini
; OXOS in-game shortcuts (spec/oxos_internal/48). One section per shortcut; the section's name is any word, shown in the log.
;   buttons = names joined by +, held together (at least two): a b x y black white ltrigger rtrigger padup paddown padleft padright start back
;             lthumb rthumb (the sticks pressed). Analog buttons count as held past half way.
;   action  = coldboot   power the console off and on (through the SMC): the BIOS, netboot and the disc start again
;             warmboot   the console's reset (through the SMC)
;             direct     stop the title and start target at once (a quick reboot); without target, the dashboard (oxos_settings.ini [dashboard])
;             upscale    show a 480p title the next way: its own picture, normal, wide-bilinear, wide-nn, wide-sharp (spec/oxos_internal/62)
;             screenshot save the picture on screen as oxos_screenshot_YYYY-MM-DD_HH-MM-SS.png; toast_message shows after it
;   target  = the XBE for direct (C:\..., E:\..., F:\..., G:\..., X:\ to Z:\, or a \Device\ path)
;   screenshot_folder = where screenshot saves its PNGs (default C:\OXOS\screenshots; made when missing, every level of it)
;   enabled = yes or no: no keeps the shortcut off (default yes)
;   toast_message = text shown on screen first (optional, up to 42 characters)
;   toast_timeout = seconds the message stays up: 1 to 30 (default 2)
;   launch_delay  = seconds from the message showing (without one: from the press) to the action: 0 to 5 (default 1); 0 acts at once, without the
;                   message

[dashboard]
enabled = yes
buttons = ltrigger + rtrigger + back + black
action = coldboot
toast_message = IN GAME RESET
toast_timeout = 2
launch_delay = 1

[bootmanager]
enabled = no
buttons = black + white
action = direct
target = C:\OXOS\apps\oxos_boot_manager.xbe
toast_message = Starting the OXOS Boot Manager
toast_timeout = 2
launch_delay = 1

[screenshot]
enabled = no
buttons = lthumb + rthumb
action = screenshot
screenshot_folder = C:\OXOS\screenshots
toast_message = Screenshot Saved

[upscale]
enabled = yes
buttons = ltrigger + rtrigger + start + white
action = upscale
```
- The `[dashboard]` shortcut is today's in-game reset: the same buttons and the same power cycle (spec 22 §6). `direct` without a target is the quick reboot to
  the dashboard of spec 22 §8, once its tests (spec 22 §8.6) pass.
- Errors (an unknown button name, fewer than two buttons, an unknown action, `direct` with a target that does not exist or on a drive OXOS does not know,
  a `toast_message` over 42 characters, a `toast_timeout` or `launch_delay` out of range or not a whole number) are logged and the shortcut is skipped;
  the others still work. No file, or no valid shortcut: the extension does not stay loaded (the kernel's last resort, §5, still works). At most 16
  shortcuts.
- 2026-12-07: the commented-out `[ftp]` shortcut became `[bootmanager]` on BLACK + WHITE (user: "rather make one for oxos_boot_manager because you can
  launch ftp from boot manager and boot manager is much more important to have a shortcut for"), off as shipped.
- The user, 2026-11-23: the shipped `[dashboard]` toast reads "IN GAME RESET". 2026-12-07: the shipped `[screenshot]` is on both sticks pressed (a
  combination titles rarely use) and off, `enabled = no` (user: "screenshots should ship as off by default like modern controllers, debugging"); every
  shipped section names it (`[dashboard]` yes, `[bootmanager]` and `[screenshot]` no); a section with `enabled = no` is read and
  checked but left out, logged `[screenshot] off (enabled = no).`; without the key a shortcut is on.

## 3. What the extension does
1. `ExtensionStart`: lists its sections (`oxos_ini_sections`, spec 34 §5.2), reads each (`oxos_ini_section`), checks them, keeps the valid ones.
2. Registers for pad changes (spec 34's `oxos_on_pad_changed`); the callback runs on the run-loop thread, at passive level, for each change of any pad's
   buttons.
3. On a change of any pad: the shortcut whose buttons are exactly the ones held fires; it is then blocked until none of its buttons is held, and until
   then no shortcut fires (letting go of one button of a combination does not fire a shorter one). A combination still held from the title before does not fire again in the next one:
   the kernel keeps the last buttons across the quick reboot and sends no change for them (spec 22 §9.2). While a shortcut waits for its toast (4.), no
   other fires. One state over all pads, not one per `Port`: nxdk titles move one pad from port to port (spec 22 §9.2).
   - `coldboot` and `warmboot`: `oxos_console_reset(OXOS_RESET_COLD)` / `(OXOS_RESET_WARM)`;
   - `direct`: `oxos_title_launch(target)`, the target's drive letter turned into its `\Device\` path first (or `oxos_title_launch(nullptr)` for the
     dashboard): the kernel suspends the title's threads, writes the launch data page and quick-reboots (spec 22 §9.3). A target that is the running
     title (`oxos_title_path()`) does nothing: no restart of the FTP server from the FTP server.
4. **With a `toast_message`:** before acting, it queues the toast (spec 36, `oxos_toast_enqueue`, bottom centre, `toast_timeout` seconds) and acts
   `launch_delay` seconds after the toast's "shown" event (user, 2026-11-23: "how long to wait before launch (i.e. time to read toast)", in whole seconds,
   0 to 5, 0 at once, default 1), so the user can read what is about to happen; the toast hiding first does not hasten it. The action never depends on
   the toast: when the toast cannot be queued (toasts off, the queue full) or is dropped, or no "shown" arrives within one second, it acts at once. Without a
   `toast_message`, `launch_delay` counts from the press; `launch_delay = 0` acts at once and shows no toast.
5. Logs each firing (`[oxos_igs] [dashboard] back + black + ltrigger + rtrigger: coldboot`, with `logging_enabled = yes`).

### 3.5 `screenshot` (2026-12-07)
The picture on screen as a PNG, at once (no `launch_delay`; the toast's box is on the video overlay, spec 36, and never in the picture):
1. The buffers from the pool, taken now and given back after: one line of pixels, one of RGB (1920 pixels at most), and 64 KB for the file's writes (8 KB
   when the pool has no 64 KB). Nothing frame-sized: a title's memory is not taken.
2. **The title held still:** `oxos_title_pause(TRUE)` (export 416, API 1.3): the kernel suspends the title's threads as before a launch (spec 22 §9.3),
   not the caller's, and waits 50 ms for each to stop. Interrupts, DPCs and the kernel's threads go on, so the GPU finishes what it was given (unlike the
   debugger's all-stop, spec 51 §6.3). `oxos_igs` 1.1.2 (2026-12-08) also holds the title's sound until just before the resume (`shared/sound_hold`,
   spec 49 §1.3): it no longer loops what it last queued, a buzz.
   - **The display held too** (2026-12-07, user: "if a screenshot request comes in before a video switch, the video mode switch should wait until
     screenshot is done and vice versa"): the kernel has one display lock, for a mode change (`AvSetDisplayMode`) or a picture (`oxos_title_pause`, from
     the pause to the resume). Each waits, at passive level (1 ms sleeps), while the other has it: a mode change under way finishes before the pause,
     and one asked for during the picture (a thread the pause does not suspend) waits until the title resumes. Above passive level a mode change does not
     wait (it cannot sleep). A quick reboot clears the lock with the rest of `.bss`.
   - **No thread is held with the disk's lock:** the hard disk's file systems take their lock inside a critical region (`HDDFSAcquireVolume`, normal kernel
     APCs off, as NT's file systems hold theirs), so the suspend waits until a title thread has left the file system; the screenshot's own writes (and a
     launch's reading of the next XBE) never wait on a suspended thread.
3. **The GPU waited for** (`shared/screen_capture`'s `WaitForGpu`): the command FIFO read to its end and PGRAPH idle, at most 500 ms, given up once the
   FIFO has not moved for 50 ms; then 40 ms so a flip waiting for the vertical blank is on screen.
4. **What is on screen:** the NV2A's registers decoded as `monitor display`'s (spec 51 §6.3): the frame buffer's physical address, size, pitch and
   format (X8R8G8B8, R5G6B5, X1R5G5B5). The display off, another format, or a frame buffer that ends past the console's RAM (`MmQueryStatistics`: a
   read there through the GPU's view never completes, `screen_capture::FitsInMemory`): no file, the toast `Screenshot Failed`.
5. **The file:** `oxos_screenshot_YYYY-MM-DD_HH-MM-SS.png` (the console's clock, UTC, as the crash dumps' names, spec 53 §4; a letter after the seconds
   when that second has one: 41 characters at most, inside FATX's 42) in the shortcut's `screenshot_folder` (2026-12-07, user: "an igs setting for
   screenshot location with default being c:\oxos\screenshots": a drive letter as `target`'s, a trailing `\` dropped, the folder and every one above it
   made when missing); created at its final size (the PNG's size is known first), so the file system allocates it once.
6. **The PNG:** read a line at a time through the GPU's linear view (0xF0000000 + the address: the GPU untiles a tiled frame buffer), a dword per read;
   each line turned into 8-bit RGB (5- and 6-bit channels widened with their top bits repeated); written as it goes: 8-bit RGB, one IDAT chunk of stored
   (uncompressed) deflate blocks, so nothing waits for compression and no frame-sized memory is needed. 640x480 is 922 218 bytes, 1280x720 2.8 MB.
7. `oxos_title_pause(FALSE)`, then the toast: `toast_message` when saved (none without one), `Screenshot Failed` whenever it was not. The log:
   `[oxos_igs] Screenshot oxos_screenshot_...png: 640x480 X8R8G8B8, GPU idle: 0x00000000.`

Measured in xemu (`test_controller`): the 640x480 PNG of the controller test title and of xemu's dashboard, the same picture as xemu's own window
(a mean difference of 1.7 of 255, xemu's scaling); the title goes on afterwards.

### 3.6 `upscale` (2027-01-01)
`oxos_video_switch_upscale` (spec/oxos_internal/62 §4) at once, then a toast with the new picture's name (62 §5) for 4 seconds: a mode change takes the picture
away for up to 3 s on a TV. The toast before it ends at once. While a toast still waits to show, a press does nothing. In a title that has one picture only:
no change, no toast. User, 2027-01-01: on as shipped, on LT + RT + START + WHITE.

## 4. What the kernel provides (spec 34)
- The pads' state from the USB host controllers' done lists (spec 22 §9.2), and change events to extensions.
- `oxos_title_launch(Path)`: spec 22 §9.3's steps; `oxos_console_reset(Kind)`: spec 22 §6's power cycle and §7's reset.
- `oxos_title_pause(Pause)` (export 416, API 1.3, §3.5): the title's threads suspended (as §9.3's step) or resumed, not the caller's; the display lock
  held from the pause to the resume (kernels after 0.6.8).

## 5. The kernel's last resort
IGS is an extension: in safe boot (B held, spec 34 §3.3), without the kernel modules' cache, or with a broken `oxos_extensions.ini`, it is not loaded. The
kernel keeps one combination of its own on the same pad state: **LT + RT + BACK + BLACK held for 3 seconds** powers the console off and on (spec 22 §6). With
IGS loaded, its `[dashboard]` shortcut fires as soon as the buttons are held, so the last resort only acts when IGS did not.

## 6. What goes
- The `XInputGetState` hook (spec 22 §1-2, `xinput_hook.S`, `HalpIgrCheck`) and the combination in the kernel (spec 22 §3): removed 2026-11-23 (the user:
  "we will rip out IGR"), replaced by spec 22 §9's pad state and §5.
- Spec 22 §8.3's two combinations: the ini's shortcuts take their place.

## 7. Tests
- Host unit tests: the ini's parsing (button names, actions, errors), the firing rule (all held, once until released, first match), on recorded pad states.
- xemu (`test_controller`, the virtual pad): a shortcut with `direct` to a test XBE fires and the XBE starts; a `coldboot` shortcut reboots; the last resort
  after 3 seconds with IGS off; a `screenshot` shortcut (LTHUMB + RTHUMB): the title goes on afterwards, and `C:\OXOS\screenshots` holds a 640x480 PNG of
  more than one colour (every chunk's CRC checked, the image data inflated). Host unit tests: `test_screen_capture.cpp` (the registers of the modes seen in
  xemu and on a 1.6, every pixel format, PNGs read back against the format).
- Consoles: the three encoders; an XDK game, an nxdk dashboard, an nxdk app; both controller ports.
