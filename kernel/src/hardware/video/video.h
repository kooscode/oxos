// Video (src/hardware/video/): the AV pack, the video encoders (Conexant, Focus, Xcalibur) and display modes, and the boot display (video.cpp; spec/stock/12
// §4, spec/stock/17-20, spec/oxos_internal/02); the NV2A graphics engine's set-up at a cold boot (nv2a.cpp, spec/oxos_internal/24) with its default channel
// context (gpu_context.h).
#pragma once
#include <core/core.h>
#include <runtime/types.h>

// The AV exports (video.cpp) and the SMC's AV pack code read at the cold boot (7 = none): a 32-bit variable, as titles read it.
XBAPI ULONG NTAPI AvSetDisplayMode(PVOID RegisterBase, ULONG Step, ULONG Mode, ULONG Format, ULONG Pitch, ULONG FrameBuffer);
XBAPI void NTAPI AvSendTVEncoderOption(PVOID RegisterBase, ULONG Option, ULONG Param, PULONG Result);
XBAPI PVOID NTAPI AvGetSavedDataAddress();
XBAPI void NTAPI AvSetSavedDataAddress(PVOID Address);
XBAPI ULONG HalBootSMCVideoMode;

namespace xk::hardware::video {

// The encoder and the boot display (video.cpp). InitVideo: at a cold boot only (boot-only code).
void InitVideo();
ULONG BootModeWord();
void PrepareBootDisplay();
// Kernel From Disk (spec/oxos_internal/54 §4): the display state of the last full mode change, handed from the flashed kernel to the disk kernel, so the disk
// kernel's first mode set with the same mode word takes the short path (spec/stock/22 §2.2) and the encoder keeps its signal.
ULONG GetDisplayState(UCHAR *Cr25Bits);
void SetDisplayState(ULONG Mode, UCHAR Cr25Bits);
void LoadBootGamma();
void VideoTablesInUse(ULONG_PTR *Start, ULONG_PTR *End);
void SmcSetOutputs(bool Enable);
// A frame buffer on screen that its owner has handed over (the boot splash's, kept for the boot video player): freed by the next AvSetDisplayMode that
// scans out another one.
void KeepScreenUntilNextMode(PVOID Screen);
// The display for one user at a time (spec/oxos_internal/48 §3.5): a mode change (AvSetDisplayMode) or a picture of the screen (a screenshot, the title
// paused: titles::PauseTitle). LockDisplay waits, at PASSIVE_LEVEL, while the other one has it; above PASSIVE_LEVEL it does not wait and returns false
// (not locked: no UnlockDisplay then). A debugger stopped in the middle of a mode change cannot wait for it: it asks IsDisplayModeChanging.
constexpr LONG DISPLAY_FREE = 0, DISPLAY_MODE_CHANGE = 1, DISPLAY_PICTURE = 2;
bool LockDisplay(LONG User);
void UnlockDisplay(LONG User);
bool IsDisplayModeChanging();
// Before each title: moves the saved display (a dashboard's persisted last picture) below 16 MB, out of the way of the title's allocations.
void MoveSavedDisplay();
extern volatile UCHAR EncoderAddress;
extern volatile ULONG ScreenWidth;       // the frame's width as the CRTC scans it out (CR01), from the last mode set; 0 before (video.cpp)
extern volatile bool ScreenUpscaled;     // a 640x480 frame is shown as 720p by the NV2A's scaler, from the last mode set (video.cpp)
// Upscale480p's values ([compatibility] upscale_480p_to_720p).
constexpr ULONG UPSCALE_OFF = 0;
constexpr ULONG UPSCALE_NORMAL = 1;        // 4:3, side bars, pixels blended
constexpr ULONG UPSCALE_WIDE_BILINEAR = 2; // the full width, pixels blended
constexpr ULONG UPSCALE_WIDE_NN = 3;       // the full width, each output pixel the nearest one
constexpr ULONG UPSCALE_WIDE_SHARP = 4;    // the full width, pixels doubled across and blended down
constexpr ULONG UPSCALE_NONE = 5;          // SwitchUpscale had nothing to switch to
extern volatile ULONG Upscale480p;
// Shows the running title with the next of these values, kept until the power is off (oxos_video_switch_upscale). At PASSIVE_LEVEL.
ULONG SwitchUpscale();
extern volatile bool Force480p; // [compatibility] force_480p: titles' 480i modes run as 480p
extern volatile bool Keep480i;  // but not this title's (oxos_title_patches.ini: force_480p = no)
// The mode word the hardware runs: the title's, or the one shown in its place.
ULONG GetOutputMode();
extern volatile bool ScreenInterlaced;   // the CRTC scans out fields (CR39 not 0xFF: 1080i), from the last mode set (video.cpp)
extern volatile ULONG EncoderProgrammed; // diagnostics: the last mode word whose encoder registers were written
extern volatile ULONG EncoderMismatches; // diagnostics: registers that read back differently after that mode set
constexpr ULONG XC_SHADOW_REGISTERS = 0x90; // the Xcalibur registers the kernel writes end at 0x81 (video_modes.inc AvpXcWrites)
extern volatile ULONG XcShadow[XC_SHADOW_REGISTERS]; // the Xcalibur's registers as last written

// The NV2A graphics engine (nv2a.cpp): cold boot, after the GPU reset.
void InitGraphicsEngine();

} // namespace xk::hardware::video
