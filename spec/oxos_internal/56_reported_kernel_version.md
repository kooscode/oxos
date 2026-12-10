# 56. The reported kernel version

Status: implemented 2026-12-09 (user). Code: `kernel/src/core/startup.cpp` (`XboxKrnlVersion`, the default), `kernel/modules/kernel_settings.cpp`
(`ApplyReportedKernelVersion`), `shared/ini_file/settings_ini.cpp` (`ReadReportedKernelVersion`), `kernel/settings/oxos_settings.ini` (`[compatibility]`).
Tests: `tests/unit/test_settings_ini.cpp` (`ReportedKernelVersionIsFourNumbers`); xemu, disc image launchers mounting CCI images with no title patch (§4).

## 1. What titles read
`XboxKrnlVersion` is a kernel data export (ordinal 324): four 16-bit numbers, Major, Minor, Build and Qfe. A title imports it like a function, but its
import slot gets the variable's address, and the title reads the numbers straight from memory: there is no call to answer. The stock kernels report their
own version (1.0.4627.1 to 1.0.5838.1).

## 2. OXOS's version: 1.0.9000.0
| Item | Value |
|---|---|
| Default | **1.0.9000.0** (user, 2026-12-09): a build number of OXOS's own, not one another BIOS reports |
| Why 8008 or more | disc image launchers (ISO attach XBEs made by disc image tools) choose their mount route by the build number: **8008 or more** → the extended request to `\Device\Virtual0\Image0`, CCI images listed; below → NKPatcher's request, no CCI (spec 16 §2). The comparison is "at least", so 9000 passes |
| Before | until 2026-12-09 OXOS reported 1.0.4627.1, the reference kernel's, and the shipped title patch file's `[*]` section (spec 25 §3) rewrote the launcher's two build comparisons at fixed addresses. A rebuilt launcher has them elsewhere: the patch found other bytes, wrote nothing, and its CCI images were not listed |
| Titles | builds of 8008 and above are in use with the title library; no title is known to need a stock version. The setting (§3) gives one back |

## 3. The setting
`C:\OXOS\oxos_settings.ini`:
```ini
[compatibility]
reported_kernel_version = 1.0.9000.0
```
| Item | Behaviour |
|---|---|
| Format | four decimal numbers from 0 to 65535 separated by dots, nothing else; quotes around it allowed; a key given twice, the last one counts |
| Missing | the kernel's own 1.0.9000.0 |
| Not understood | the kernel's own 1.0.9000.0; the serial log says "reported_kernel_version not understood" |
| When | at every cold boot, by the kernel settings module (spec 43), before the first title; not in safe mode (user, 2026-12-10: safe mode and the File Manager are decided before any setting is read or applied, and safe mode reads none: titles there see the kernel's own 1.0.9000.0); every cold boot outside safe mode logs the version on the serial port |
| Quick reboots | `XboxKrnlVersion` is in `.persist`: quick reboots restore `.data` from its copy, not `.persist`, so the value read at the cold boot stays |
| Without the kernel modules | the default |
| Cost to titles | none: the reading is module code, and the variable moved from `.data` to `.persist` |

`[compatibility]` also holds `show_exfat_as_fatx` (spec 05 §3.1), moved there from `[storage]` the same day (user, 2026-12-09).

## 4. Checked (2026-12-09, xemu)
| Launcher | Image | Result with no `[*]` patch |
|---|---|---|
| a disc image tool's attach XBE (build comparisons at 0x11F40 and 0x11FC5) | one CCI file of 5.17 GB on exFAT | listed, mounted with the extended request (1 part), the title plays (with the CCI reading fix of spec 16 §4) |
| a rebuild of the same launcher (comparisons at 0x138CE and 0x13953) | two CCI parts below 4 GB | listed, mounted (2 parts), the title plays |
