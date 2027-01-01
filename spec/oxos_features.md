# OXOS features: what OXOS adds to a stock Xbox kernel

One page for everything OXOS has that the retail Xbox kernel does not, and everything planned next, each with its spec. The kernel itself is a complete,
clean-room retail kernel (every function and variable, specs in [`stock/`](stock/)); this page lists only what goes beyond it. Every file and folder OXOS uses: [`oxos_disk_layout.md`](oxos_disk_layout.md).

**Keeping it current:** a feature gets a row here when it is proposed or decided, with its spec (`oxos_internal/NN_name.md`, numbered in the order written).
When it ships, its row moves from "Planned" to "Implemented" and its ⬜ becomes ✅. Development aids are listed at the end.

## Implemented

### Boot and hardware
| Feature | What it does | Spec |
|---|---|---|
| ✅ Open BIOS image | OXOS's own 2BL, reset code and X-code interpreter: no Microsoft code and no boot-ROM dump in the image | [stock 01 §5](stock/01_boot.md), [27 §5](oxos_internal/27_xcode_write_checks.md) |
| ✅ Every console revision, 1.0 to 1.6 | the Conexant, Focus and Xcalibur video encoders; one image for all of them | [02](oxos_internal/02_display_modes.md), [28](oxos_internal/28_1_6_console.md), [stock 17–20](stock/17_av_display_mode.md) |
| ✅ 128 MB consoles | the upper 64 MB for titles without the "limit to 64 MB" flag (homebrew, Chihiro titles), as the development-kit kernel; the retail kernel uses only 64 MB | [stock 09 §10](stock/09_memory_manager.md) |
| ✅ Display modes | progressive, HD (720p/1080i) and VGA timings, widescreen | [02](oxos_internal/02_display_modes.md) |
| ✅ Boot splash | OXOS's vector logo on a cold boot: a quick fade-in, 4 s to hold X (File Manager) or B (safe mode); no sound (the jingle and the animation were removed 2026-11-17) | [00](oxos_internal/00_boot_splash.md), [17](oxos_internal/17_boot_jingle.md) |
| ✅ Sound after every title switch | the sound codec is never reset at a title switch (as stock); a codec a title froze is found at the next switch, and the console powers off and on and makes the same launch again, with a toast | [46](oxos_internal/46_codec_handover.md) |
| ✅ Boot without a DVD drive | consoles with the drive removed or disconnected boot normally | [08](oxos_internal/08_no_dvd_drive.md) |
| ✅ Reliable cold boots | DRAM refresh, GPU clock, memory-interface and X-code write checks; bus masters stopped at entry; graphics engine brought up | [10](oxos_internal/10_dma_quiesce.md), [20](oxos_internal/20_dram_refresh.md), [24](oxos_internal/24_graphics_engine_init.md), [26](oxos_internal/26_gpu_clock.md), [27](oxos_internal/27_xcode_write_checks.md) |
| ✅ Error screens that explain themselves | what happened and what to try, instead of a bare number; a crash shows its code and parameters | [29](oxos_internal/29_error_screens.md) |
| ✅ Kernel From Disk, Live Update and the Boot Manager | the OXOS in flash boots an OXOS image from `C:\OXOS\bios\`; the Boot Manager (B at power-on) picks it, installs releases over the internet with the settings kept, and turns settings and extensions on and off | [54](oxos_internal/54_kernel_from_disk.md) |
| ✅ OXOS Loader | OXOS without OXOS in the flash, started as an XBE from any dashboard | [55](oxos_internal/55_oxos_loader.md) |
| ✅ Safe boot | B held at power-on: no extensions, no boot video, no cold-boot settings, and the Boot Manager as the dashboard | [39 §1.1](oxos_internal/39_oxos_setup.md) |

### Disks
| Feature | What it does | Spec |
|---|---|---|
| ✅ exFAT disks | one PC-readable volume of any size, Xbox partitions as folders, names up to 255 characters, files of 4 GB and more; fast allocation (v0.4.8); cache partitions keep their format across a power-off | [05](oxos_internal/05_exfat_storage_spec.md), [06](oxos_internal/06_exfat_storage_plan.md), [07](oxos_internal/07_exfat_driver.md) |
| ✅ Large disks (LBA48) | disks beyond 137 GB; FATX disks with extra F:/G: partitions | [04](oxos_internal/04_lba48.md) |
| ✅ Blank disk to dashboard | a blank or foreign disk is formatted as exFAT at boot; delete all partitions | [30](oxos_internal/30_disk_format.md) |
| ✅ Disk check | after an unsafe shutdown the next power-on checks the exFAT disk and repairs it; any disk from the Boot Manager | [61](oxos_internal/61_disk_check.md) |
| ✅ Power cuts and power-off | writes ordered so a power cut leaves at worst lost space or a file under two names; the disk is flushed before the power goes | [07](oxos_internal/07_exfat_driver.md), [58](oxos_internal/58_power_off.md) |
| ✅ Faster disk modes | UDMA 3 to 6 with an 80-wire cable (`master_udma`), tested in the Boot Manager | [57](oxos_internal/57_hard_disk_udma_modes.md) |

### Titles
| Feature | What it does | Spec |
|---|---|---|
| ✅ Titles from disc images | titles run from disc images (XISO, full dumps, CCI) and folders on the hard disk | [16](oxos_internal/16_virtual_discs.md) |
| ✅ Dashboard choice | starts the dashboards `C:\OXOS\oxos_settings.ini` lists, in order (EvoX, the XBL Dashboard, ... in the shipped file), else `C:\xboxdash.xbe` as stock (2026-11-17) | [19](oxos_internal/19_dashboard_choice.md) |
| ✅ Title compatibility and title patches | answers games expect; per-title patches from `oxos_title_patches.ini` | [25](oxos_internal/25_title_compatibility.md) |
| ✅ Launch redirects | `[launch_redirect]` in `oxos_settings.ini` starts another XBE in place of one a title launches | [33](oxos_internal/33_launch_redirect.md) |
| ✅ Trainers from dashboards | the title-start call dashboards patch for trainers (XBMC4Gamers); the trainer pack | [23](oxos_internal/23_trainer_hook.md), [trainer pack](../third_party/xbox_trainers/README.md) |
| ✅ Universal Trainers | a game's trainer and chosen cheats from any dashboard, disc image or disc; a trainer menu before the game (`oxos_trainers.xbe`) or `oxos_trainers.ini` (extension `oxos_trainers.xos`) | [37](oxos_internal/37_universal_trainers.md) |
| ✅ Trainers found automatically | the menu adds new `.etm` files to `oxos_trainers.ini` at every start (or on its own from a dashboard); the player picks among a title's trainers, those for another build marked; a title update gets the menu, not the disc | [37 §7](oxos_internal/37_universal_trainers.md) |
| ✅ In-game shortcuts | buttons held together in any title (XDK or nxdk) reset the console or start an XBE, after a toast; LT + RT + BACK + BLACK resets as the in-game reset did (`oxos_igs.xos`, `oxos_igs.ini`) | [48](oxos_internal/48_in_game_shortcuts.md), [22 §9](oxos_internal/22_in_game_reset.md) |
| ✅ Screenshots | both sticks pressed in any title save the picture on screen as a PNG in `C:\OXOS\screenshots\` (an in-game shortcut, `action = screenshot`, `screenshot_folder`); XODK's tools take one from a PC through the debugger (`monitor display`) | [48 §3.5](oxos_internal/48_in_game_shortcuts.md), [51 §6.3](oxos_internal/51_gdb_debugger.md) |
| ✅ 480i in 480p, 480p in 720p | a title that asks for 480i is shown in 480p (`force_480p`, exceptions per title), a 480p title can be shown in 720p by the GPU's scaler (`upscale_480p_to_720p`), and LT + RT + START + WHITE switches between the pictures in the game | [62](oxos_internal/62_upscaling.md) |
| ✅ Modern controllers | wired Xbox One / Series and PS5 pads in every title, beside original controllers and memory units (`oxos_usb.xos`) | [50](oxos_internal/50_modern_controllers.md) |
| ✅ Boot video | a video of the user's choice (`.mpg`, 16:9) from `C:\OXOS\boot_videos\` before the dashboard or first title, after cold boots or every reboot (`[boot_video]` in `oxos_settings.ini`; player app `oxos_boot_video.xbe`); any button skips it | [38](oxos_internal/38_boot_video.md) |
| ✅ Toasts | short messages over a running title on the GPU's video overlay, queued by extensions (`oxos_toast_enqueue`); the kernel names each title's video mode ("Video Mode: 720p", `[toasts] show_video_mode`); the user chooses where they show and their colours (`toast_location`, `text_color`, `bg_color`, `border_color`) | [36](oxos_internal/36_toasts.md) |

### On the console
| Feature | What it does | Spec |
|---|---|---|
| ✅ OXOS File Manager | hold X at boot: upload files and launch XBEs from a browser, also on a blank disk | [31](oxos_internal/31_upload_server.md), [32](oxos_internal/32_file_manager_button.md) |
| ✅ Kernel modules | launch-time kernel code (the extension loader, the settings, launch redirects, the dashboard order, title patches) and what few titles need (UDF, the disk formatter) mapped from `C:\OXOS\cache\oxos_kernel.cache` only while in use, not resident | [43](oxos_internal/43_kernel_modules.md) |
| ✅ Kernel extensions and their SDK | `.xos` files that hook kernel functions and title events, run while a title runs; safe mode (hold B) | [34](oxos_internal/34_kernel_extensions.md), [SDK](../sdk/README.md) |
| ✅ Run-once extensions | an extension that only prepares a launch (Universal Trainers) gives its memory back before the title starts | [34 §4.3a](oxos_internal/34_kernel_extensions.md) |
| ✅ Log files | `C:\OXOS\log\`, rotated at 10 MB, also for extensions | [35](oxos_internal/35_log_files.md) |


### Developer Support
| Feature | What it does | Spec |
|---|---|---|
| ✅ Netboot | a console boots kernels and titles served by a PC, without reflashing | [09](oxos_internal/09_netboot.md) |
| ✅ Homebrew development on a real console | build, send, run and debug XODK apps on a real console from VS Code or gdb: F5 sends the app with its assets through the console's FTP server and stops it at its start (`tools/oxos_deploy.py`); `oxos_gdb.xos` over the LAN on any modchip (its own address and mDNS name, titles keep their network) or the serial port | [41](oxos_internal/41_remote_debugging.md), [51](oxos_internal/51_gdb_debugger.md), [52](oxos_internal/52_network_debugging.md) |
| ✅ Crash dumps | a kernel crash saves the console's memory, read back on a PC to the line of code | [53](oxos_internal/53_crash_dumps.md) |
| ✅ Profiler queries | sampling profiler, thread switches, performance counters and GPU state over the network while a title runs | [52 §4.8](oxos_internal/52_network_debugging.md) |
| ✅ Debug serial port | the kernel's log on COM1 (serial builds) | [03](oxos_internal/03_debug_serial.md) |
| ✅ Kernel call tracer | records a title's last kernel calls, to trace a hang or crash | [01](oxos_internal/01_kernel_call_tracer.md) |
| ✅ Host unit tests and the regression run | the kernel's core tested on a PC; `make regression`: unit tests and every xemu phase | [11](oxos_internal/11_host_unit_tests.md), [tests](../tests/README.md) |
| ✅ Title memory watched | boot-only code freed before the first title; `make test_memory` and `make regression` hold what a title is given to 16 212 pages on 64 MB (stock: 16 216) | [18](oxos_internal/18_boot_memory.md) |
| ✅ MCPX boot-ROM dumper | dumps a console's MCPX boot ROM over the network | [12](oxos_internal/12_mcpx_dump.md) |


## Planned
| Feature | What it will do | Status | Spec |
|---|---|---|---|
| ⬜ A at boot, and no splash | A held at power-on opens the settings; an EEPROM setting skips the splash | proposal (2026-11-15) | [39 §1.1](oxos_internal/39_oxos_setup.md) |
| ⬜ Pause, and suspend to disk | an in-game shortcut pauses any title (threads frozen, sound stopped, a toast until it goes on); suspend writes the paused title and the hardware state to disk, powers off, and resumes it at the next power-on | proposal (2026-11-23) | [49](oxos_internal/49_pause_and_suspend.md) |
| ⬜ Play time | an extension keeps the time played per game in `C:\OXOS\playtime\`, readable by any dashboard; the XBL Dashboard also sends it to an online service at start | proposal (2026-11-15) | [42](oxos_internal/42_play_time.md) |
| ⬜ OXOS features as extensions | Move `Title patches`, `Netboot` and `Kernel call tracer` features to Kernel Extensions so resident kernel gets smaller - winning back title memory, today the kernel has about 0.06 % less memory available than stock ([18 §7](oxos_internal/18_boot_memory.md)) | decided (2026-11-13), not built | [34 §10](oxos_internal/34_kernel_extensions.md) |
| ⬜ Extensions: the rest | `oxos_resolve_path`; the error screen names a crashed extension | open items | [34](oxos_internal/34_kernel_extensions.md) |
| ⬜ USB sticks as memory units | a stick formatted exFAT, FAT32 or FAT16 on a PC is a memory unit, rooted at its `/OXOS` folder and described by `/OXOS/oxos_memory_unit.ini` on the stick; standard FATX units unchanged | planned | [06](oxos_internal/06_exfat_storage_plan.md) |


