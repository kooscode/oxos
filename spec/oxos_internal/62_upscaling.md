# 62. 480i titles in 480p, and 480p titles in 720p

Status: **implemented 2027-01-01**. OXOS's own design. Code: `kernel/src/hardware/video/video.cpp` (`ProgressiveModeFor`, `ScaledModeFor`, `SwitchUpscale`), the
settings in `kernel/modules/kernel_settings.cpp` and `shared/ini_file/settings_ini.cpp`, the exceptions in `kernel/modules/title_patcher.cpp`, the shortcut in
`kernel/extensions/oxos_igs/`. Tests: §7.

**Credit:** CrunchBite's [xbox-hd-video-upscaler](https://github.com/CrunchBite/xbox-hd-video-upscaler) found that the NV2A's flat-panel scaler can show titles
in 720p without patching them, and its README documents the registers. None of its code is in OXOS, and none was read. The names of the scaler's bits are
nouveau's ([`nvreg.h`](https://github.com/torvalds/linux/blob/4282ca8931bb8199f569bb2bb46752b22b6b31f4/drivers/gpu/drm/nouveau/dispnv04/nvreg.h#L399-L407)).

## 1. Settings
`[compatibility]` in `C:\OXOS\oxos_settings.ini`, read at a cold boot only:

| Key | Values | Missing or not understood |
|---|---|---|
| `force_480p` | `yes`: a title's 480i is shown in 480p; `no` | `yes` |
| `upscale_480p_to_720p` | `no`, `normal`, `wide-bilinear`, `wide-nn`, `wide-sharp` (§2): how a 480p title starts | `no` |

- Safe mode reads neither: both are off.
- `force_480p = no` in a title's section of `oxos_title_patches.ini` keeps that title in 480i. None is listed as shipped.
- Both need the HDTV pack (AV pack 4), and 480p or 720p allowed in the console's video settings (EEPROM video flags 0x80000, 0x20000).

## 2. 480p in 720p
The title's frame buffer, pitch and mode word stay its own: `AvSendTVEncoderOption`'s mode query answers the title's word (`CurrentMode`). The hardware runs
another word (`OutputMode`), which every encoder access goes by.

| Title's mode word | Hardware's word | NV2A row | Picture |
|---|---|---|---|
| 0x88070701 (640x480), `normal` | 0x88090902 | 9 | 960 of 1280 pixels, side bars: 1.5x each way |
| the same, the wide values, or with the widescreen bit 0x10000000 and any value | 0x880A0902 | 0x0A | 1280 pixels: 2x across, 1.5x down |
| 0x88110F01 (640x480, 10:11 pixels) | the same two | 9, 0x0A | 872 or 1164 pixels, centred (below) |
| any other | its own | its own | not scaled |

- The encoder runs its 720p row. The sync registers (0x68080C, 0x680810, 0x68082C) come from the NV2A's own 720p row 0x0B: the scaled rows' put the picture
  40 pixels to the right on the Xcalibur and 2 lines off on the Focus.
- **10:11 pixels:** the horizontal step is given in 0x680898 (source pixels per output pixel, 4.28 fixed point, the low 13 bits 0) instead of derived from the
  CRTC's width; 0x680834 and 0x680838 hold the first and last pixel shown.

### 2.1 The filter (0x680880)
Measured with a line pattern on a console, the output captured without compression:

| Bits | nouveau's name | Effect |
|---|---|---|
| 0, 4 | XSCALE_ENABLE, YSCALE_ENABLE | scaling across, down |
| 8, 12 | XINTERP_BILINEAR, YINTERP_BILINEAR | set: neighbouring pixels are blended; clear: each output pixel is the nearest one |
| 20, 24 | XWEIGHT_ROUND, YWEIGHT_ROUND | rounding of the blend's weights: at most 6 of 255 grey levels. Always set, as in every mode of the reference |
| 16, 17 | none | no picture while set |

| Value | Bit 8 | Bit 12 |
|---|---|---|
| `normal`, `wide-bilinear` | 1 | 1 |
| `wide-nn` | 0 | 0 |
| `wide-sharp` | 0 | 1: 2x across is exact without blending, 1.5x down is not |

## 3. 480i in 480p
| Title's CRTC row | Shown as |
|---|---|
| 0x01 (640) | 0x88070701 |
| 0x02 (720) | 0x88080801 |
| 0x0F (640, 10:11) | 0x88110F01 |

- The widescreen bit is kept. The 640-pixel ones can then be scaled as in §2.
- **Left in 480i:** 625-line modes, and a frame of fields (pitch below 640 pixels: 640x240, every second line half a line off), whose lines belong to one field.
- **The field on the Conexant:** with the scaler on, the field input (port 0x80C0 bit 5) reads the same at every vertical blank, even or odd by the mode set.
  A video player that waits for a field that is not odd would wait for ever. When three blanks in a row read odd after such a mode set, the polarity of the
  encoder's field output (register 0xC6 bit 5) is inverted.

## 4. The in-game switch
`action = upscale` of `oxos_igs` (spec 48 §3.6), through export 420 `oxos_video_switch_upscale` (spec 34 §9.1).
- Each call goes to the next value that changes the picture: `no`, `normal`, `wide-bilinear`, `wide-nn`, `wide-sharp`, `no`. A widescreen title skips `normal`.
  It works whatever `upscale_480p_to_720p` is, and the choice stays until the power is off.
- A change of `OutputMode` is a full mode set with the title's last format and pitch and the frame now shown, then the screen on. Between the wide values only
  0x680880 is written: no black screen.
- A title in another mode: nothing changes, and the call returns `OXOS_UPSCALE_NONE`.
- It holds the display lock (spec 48 §3.5).

## 5. Toasts
- The video mode's (spec 36 §2.1): `Video Mode: 480i > 480p`, `Upscale: 480p > 720p`.
- The switch's: `Video Mode: 480p`, `Upscale: 720p (4:3)`, `Upscale: 720p (16:9)`, `Upscale: 720p (16:9 NN)`, `Upscale: 720p (16:9 Sharp)`.
- The overlay is placed in the title's 480 lines and scaled with them.

## 6. Limits
- The title renders what it always did; only the output is larger.
- Nothing finds out that a title misbehaves in 480p: it needs its line in `oxos_title_patches.ini`.
- 720-pixel 480p is not scaled.

## 7. Tests
- Host: `test_settings_ini.cpp`, `test_title_patcher_ini.cpp`, `test_toasts.cpp`, `test_in_game_shortcuts.cpp`.
- Consoles with each encoder (2027-01-01): a title in 480p, 480i and 480p with 10:11 pixels, the switch pressed through every value, 0x680880, 0x680898 and
  0x680834 read after each, and again after the title set its own mode once more. xemu does not keep these registers.
